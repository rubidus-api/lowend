#!/usr/bin/env python3
"""Independent Z3-based translation validator, rule prover, and drop-cert checker for .gir.

Usage:
  python3 tests/gir_tv.py verify BEFORE.gir AFTER.gir [--func @name] [--timeout-ms N] [--require-z3]
  python3 tests/gir_tv.py check-rules [--timeout-ms N] [--require-z3]
  python3 tests/gir_tv.py check-certs BEFORE.gir AFTER.gir
  python3 tests/gir_tv.py selftest [--timeout-ms N] [--require-z3]

Exit codes:
  0  proved equivalent (unsat), certificates match, or skipped because z3 is not installed
  1  counterexample found (sat), proof unknown/timeout, certificate mismatch, or self-test failure
  2  usage error, parse error, or --require-z3 with z3 missing
"""
import argparse
import concurrent.futures
import copy
import dataclasses
import os
import re
import struct
import sys
import zlib
from dataclasses import dataclass, field

try:
    import z3  # type: ignore
    from z3 import z3util
except ImportError:
    z3 = None


# ---------------------------------------------------------------------------
# Minimal independent .gir parser (supports the full canonical syntax)
# ---------------------------------------------------------------------------

TY_INT_BITS = {"i1": 1, "i8": 8, "i16": 16, "i32": 32, "i64": 64, "i128": 128}
ALL_INT_BITS = (1, 8, 16, 32, 64, 128)
LANES = {"v16xi8": 8, "v8xi16": 16, "v4xi32": 32, "v2xi64": 64, "v4xf32": 32, "v2xf64": 64}  # bits of a lane


@dataclass
class ValDecl:
    name: str
    ty: str


@dataclass
class Node:
    results: list[ValDecl]
    op: str
    args: list[str]
    attrs: dict[str, str]
    flags: set[str]
    loc: str = ""
    sym: str = ""
    # region-specific
    params: list[tuple[str, str, str | None]] = field(default_factory=list)  # (name, ty, init)
    body: list["Node"] = field(default_factory=list)
    else_body: list["Node"] = field(default_factory=list)
    cases: list[tuple[int, list["Node"]]] = field(default_factory=list)
    default_body: list["Node"] = field(default_factory=list)
    exit_k: int = 0
    raw_line: str = ""


@dataclass
class Func:
    name: str
    params: list[tuple[str, str, str]]  # (name, ty, abi_mod)
    ret_tys: list[str]
    attrs: set[str]
    body: list[Node]
    drop_certs: list[str] = field(default_factory=list)


@dataclass
class Event:
    """A call to code unknown here, or a volatile access. It happens when `act`; it sees `mem`, if that is given."""

    act: object
    parts: list
    mem: object = None


@dataclass
class LoopRun:
    """One round of a loop from any state. The k-th loops of two programs share the names of that state and of what
    comes after them, which is right once they are entered alike and one round from there goes alike."""

    act: object  # entered
    init: list
    mem: object  # at the entry
    after: object = None  # the ExecState one round later
    params: list = field(default_factory=list)  # any state: the values and the memory a round starts from
    start: object = None
    ends: object = None  # how it ends, and the memory it leaves
    left: object = None
    results: dict = field(default_factory=dict)  # by exit level: when it is left so, and the values it gives


@dataclass
class Module:
    ptr_bits: int = 64
    traps: dict[int, int] = field(default_factory=dict)  # code -> exit
    structs: dict[str, int] = field(default_factory=dict)  # name -> size
    aligns: dict[str, int] = field(default_factory=dict)  # name -> alignment
    data: dict[str, bytes] = field(default_factory=dict)
    externs: set[str] = field(default_factory=set)
    funcs: dict[str, Func] = field(default_factory=dict)
    drop_certs: list[str] = field(default_factory=list)
    disjoint: set[tuple[int, int]] = field(default_factory=set)  # memory classes, both ways round
    touched: list[tuple] = field(default_factory=list)  # (when, address, bytes, class, writes)
    claims: list = field(default_factory=list)  # what the disjoint statements promise of this run
    events: list["Event"] = field(default_factory=list)  # what an observer sees, in the order written
    loops: list["LoopRun"] = field(default_factory=list)  # the loops met, in the order written
    prods: list[tuple] = field(default_factory=list)  # (a, b): what plain multiplications were given
    cmps: list[tuple] = field(default_factory=list)  # (a, b): what comparisons were given
    places: list = field(default_factory=list)  # what ptradd gave
    quots: list[tuple] = field(default_factory=list)  # (signed, a, d, a/d): divisions by a constant left as unknowns
    cut: set[str] = field(default_factory=set)  # functions whose calls stay events (verify_modules)
    unfold: dict[str, int] = field(default_factory=dict)  # but calls of itself followed so many levels deep
    leads: dict[str, Func] = field(default_factory=dict)  # what stands for a call of a function that asks first (lead)
    prune: bool = False  # calls that no input reaches are no events: following a call can show it
    symbols: set[str] = field(default_factory=set)  # whose address was taken
    side: str = ""  # put into the names of what a loop carries and gives, where they are not taken to be equal
    trace: list[tuple] = field(default_factory=list)  # ("enter", k), ("leave", k), ("event", k) as they are met
    slots: list[tuple] = field(default_factory=list)  # (address, size, where in the source)
    slot_plan: list[tuple] | None = None  # the slots of the other program still to be met: a slot takes its place
    bounds: list[tuple] = field(default_factory=list)  # (place in trace, claim): each access is inside its object
    returns: int = 0  # how many returns of the function itself were met
    readable: list[tuple] = field(default_factory=list)  # (span, when, p, n): what the `readable` statements say
    ranges: list[tuple] = field(default_factory=list)  # (place in trace, span, when, address, bytes, a load, root)
    span: int = 0  # goes up where memory may be taken away: at a call that may reach C, at a loop with one in it
    shown: set[int] = field(default_factory=set)  # slots whose address goes where it is not followed
    kept: dict[str, bytes] = field(default_factory=dict)  # data that holds what it began with (kept_data)
    rounds: bool = False  # loops that constants alone end are run round by round, not from any state
    highs: list[tuple] = field(default_factory=list)  # (signed, a, m, high half of a*m), for a constant m likewise


class GirParseError(Exception):
    pass


TOK_RE = re.compile(
    r"""
    (?P<STR>"(?:\\.|[^"\\])*")
    | (?P<SYM>@[A-Za-z0-9_.$]+|@"(?:\\.|[^"\\])*")
    | (?P<VAL>%[A-Za-z0-9_.$]+)
    | (?P<ST>\$[A-Za-z0-9_.$]+)
    | (?P<LOC>!-|![0-9]+:[0-9]+(?:[ ]@(?:"[^"]*"|[^\s"]+))?)
    | (?P<ARROW>->)
    | (?P<PUNCT>[(){},:=])
    | (?P<NUM>-?0x[0-9a-fA-F_]+(?:\.[0-9a-fA-F]+)?(?:p[+-]?[0-9]+)?|-?[0-9]+|-(?:inf|nan)\b)
    | (?P<WORD>[A-Za-z_][A-Za-z0-9_.$]*)
    | (?P<WS>[ \t\r]+)
    """,
    re.VERBOSE,
)


def strip_comment_and_certs(line: str) -> tuple[str, str | None]:
    in_str = False
    esc = False
    for i, ch in enumerate(line):
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
        else:
            if ch == '"':
                in_str = True
            elif ch == ";":
                cmt = line[i + 1 :].strip()
                cert = cmt if cmt.startswith("drop:") else None
                return line[:i].rstrip(), cert
    return line.rstrip(), None


def tokenize_line(text: str) -> list[tuple[str, str]]:
    out = []
    pos = 0
    while pos < len(text):
        m = TOK_RE.match(text, pos)
        if not m:
            raise GirParseError(f"unexpected char {text[pos]!r} in {text!r}")
        kind = m.lastgroup
        if kind != "WS":
            out.append((kind, m.group(0)))
        pos = m.end()
    return out


def parse_int_lit(tok: str) -> int:
    s = tok.replace("_", "")
    return int(s, 0)


def parse_gir(text: str) -> Module:
    mod = Module()
    lines = text.splitlines()
    raw_lines: list[tuple[int, list[tuple[str, str]], str]] = []
    all_certs: list[tuple[int, str]] = []
    held = None  # the place the last place line gave
    for idx, line in enumerate(lines, 1):
        code, cert = strip_comment_and_certs(line)
        if cert is not None:
            mod.drop_certs.append(cert)
            all_certs.append((idx, cert))
        if not code.strip():
            continue
        toks = tokenize_line(code)
        if toks and toks[0][0] == "WORD" and toks[0][1] == "func":
            held = None
        if toks and toks[0][0] == "LOC":  # a place line: for the statements below
            held = None if toks[0][1] == "!-" else toks[0]
            continue
        if toks and held and toks[0][1] not in ("}", "case", "default") and not any(k == "LOC" for k, _ in toks):
            toks.insert(len(toks) - (toks[-1] == ("PUNCT", "{")), held)
        if toks:
            raw_lines.append((idx, toks, code.strip()))

    i = 0

    def peek_line():
        return raw_lines[i] if i < len(raw_lines) else None

    def next_line():
        nonlocal i
        ln = raw_lines[i]
        i += 1
        return ln

    def parse_lhs(toks: list[tuple[str, str]]) -> tuple[list[ValDecl], int]:
        # returns (results, index_after_eq) or ([], 0)
        if toks[0][0] == "WORD":
            return [], 0  # an operation that gives nothing; an "=" after it is an attribute's
        eq_idx = -1
        for k, (tk, tv) in enumerate(toks):
            if tk == "PUNCT" and tv == "{":
                break
            if tk == "PUNCT" and tv == "(":
                break
            if tk == "PUNCT" and tv == "=":
                eq_idx = k
                break
        if eq_idx < 0:
            return [], 0
        lhs = toks[:eq_idx]
        res: list[ValDecl] = []
        k = 0
        while k < len(lhs):
            tk, tv = lhs[k]
            if tk == "ST":
                res.append(ValDecl(tv, "st"))
                k += 1
            elif tk == "VAL":
                if k + 2 >= len(lhs) or lhs[k + 1] != ("PUNCT", ":"):
                    raise GirParseError(f"expected ': type' after {tv}")
                res.append(ValDecl(tv, lhs[k + 2][1]))
                k += 3
            else:
                raise GirParseError(f"bad LHS token {tv!r}")
            if k < len(lhs):
                if lhs[k] == ("PUNCT", ","):
                    k += 1
                else:
                    raise GirParseError(f"expected ',' in LHS, got {lhs[k][1]!r}")
        return res, eq_idx + 1

    def parse_attrs_and_args(toks: list[tuple[str, str]]) -> tuple[list[str], dict[str, str], set[str], str]:
        args: list[str] = []
        attrs: dict[str, str] = {}
        flags: set[str] = set()
        loc = ""
        k = 0
        while k < len(toks):
            tk, tv = toks[k]
            if tk == "PUNCT" and tv == ",":
                k += 1
                continue
            if tk == "LOC":
                loc = tv
                k += 1
                continue
            if tk == "WORD" and k + 2 < len(toks) and toks[k + 1] == ("PUNCT", "="):
                attrs[tv] = toks[k + 2][1]
                k += 3
                continue
            if tk == "WORD" and tv in ("volatile", "export", "cabi"):
                flags.add(tv)
                k += 1
                continue
            if tk in ("VAL", "ST", "NUM", "SYM", "WORD"):
                args.append(tv)
                k += 1
                continue
            raise GirParseError(f"unexpected operand token {(tk, tv)!r}")
        return args, attrs, flags, loc

    def parse_block() -> list[Node]:
        nonlocal i
        nodes: list[Node] = []
        while i < len(raw_lines):
            lno, toks, rtxt = peek_line()
            if toks[0] == ("PUNCT", "}"):
                if len(toks) > 1 and toks[1] == ("WORD", "else"):
                    # Keep the trailing 'else {' token stream for the enclosing 'if'
                    raw_lines[i] = (lno, toks[1:], rtxt[1:].strip())
                else:
                    next_line()
                return nodes
            next_line()
            res, pos = parse_lhs(toks)
            if pos >= len(toks):
                raise GirParseError(f"line {lno}: empty RHS")
            op_tok = toks[pos]
            op = op_tok[1]
            rest = toks[pos + 1 :]

            if op == "if":
                # if %cond [!loc] {
                if not rest or rest[-1] != ("PUNCT", "{"):
                    raise GirParseError(f"line {lno}: expected '{{' after if")
                cond_toks = rest[:-1]
                cond_args, attrs, flags, loc = parse_attrs_and_args(cond_toks)
                then_b = parse_block()
                else_b: list[Node] = []
                # check '} else {'
                if i < len(raw_lines):
                    nxt_toks = raw_lines[i][1]
                    if nxt_toks and nxt_toks[0] == ("WORD", "else"):
                        next_line()
                        else_b = parse_block()
                nodes.append(
                    Node(res, "if", cond_args, attrs, flags, loc, body=then_b, else_body=else_b, raw_line=rtxt)
                )
                continue

            if op == "block":
                if not rest or rest[-1] != ("PUNCT", "{"):
                    raise GirParseError(f"line {lno}: expected '{{' after block")
                _, attrs, flags, loc = parse_attrs_and_args(rest[:-1])
                b = parse_block()
                nodes.append(Node(res, "block", [], attrs, flags, loc, body=b, raw_line=rtxt))
                continue

            if op == "loop":
                if not rest or rest[-1] != ("PUNCT", "{"):
                    raise GirParseError(f"line {lno}: expected '{{' after loop")
                hdr = rest[:-1]
                params: list[tuple[str, str, str | None]] = []
                loc = ""
                if hdr and hdr[-1][0] == "LOC":
                    loc = hdr[-1][1]
                    hdr = hdr[:-1]
                if hdr and hdr[0] == ("PUNCT", "("):
                    if hdr[-1] != ("PUNCT", ")"):
                        raise GirParseError(f"line {lno}: missing ')' in loop header")
                    inner = hdr[1:-1]
                    k = 0
                    while k < len(inner):
                        ptk, ptv = inner[k]
                        if ptk == "ST":
                            if k + 2 >= len(inner) or inner[k + 1] != ("PUNCT", "="):
                                raise GirParseError(f"line {lno}: bad loop state param")
                            params.append((ptv, "st", inner[k + 2][1]))
                            k += 3
                        elif ptk == "VAL":
                            if k + 4 >= len(inner) or inner[k + 1] != ("PUNCT", ":") or inner[k + 3] != ("PUNCT", "="):
                                raise GirParseError(f"line {lno}: bad loop value param")
                            params.append((ptv, inner[k + 2][1], inner[k + 4][1]))
                            k += 5
                        else:
                            raise GirParseError(f"line {lno}: bad loop header token {ptv!r}")
                        if k < len(inner):
                            if inner[k] == ("PUNCT", ","):
                                k += 1
                            else:
                                raise GirParseError(f"line {lno}: expected ',' in loop header")
                b = parse_block()
                nodes.append(Node(res, "loop", [], {}, set(), loc, params=params, body=b, raw_line=rtxt))
                continue

            if op == "switch":
                if not rest or rest[-1] != ("PUNCT", "{"):
                    raise GirParseError(f"line {lno}: expected '{{' after switch")
                sw_args, attrs, flags, loc = parse_attrs_and_args(rest[:-1])
                cases: list[tuple[int, list[Node]]] = []
                default_b: list[Node] = []
                while i < len(raw_lines):
                    ctoks = raw_lines[i][1]
                    if ctoks == [("PUNCT", "}")]:
                        next_line()
                        break
                    if ctoks[0] == ("WORD", "case"):
                        next_line()
                        cv = parse_int_lit(ctoks[1][1])
                        cb = parse_block()
                        cases.append((cv, cb))
                    elif ctoks[0] == ("WORD", "default"):
                        next_line()
                        default_b = parse_block()
                    else:
                        raise GirParseError(f"line {raw_lines[i][0]}: expected case/default in switch")
                nodes.append(
                    Node(
                        res,
                        "switch",
                        sw_args,
                        attrs,
                        flags,
                        loc,
                        cases=cases,
                        default_body=default_b,
                        raw_line=rtxt,
                    )
                )
                continue

            if op in ("call", "tailcall", "calli", "calli.c"):
                sym = ""
                idx = 0
                if idx < len(rest) and rest[idx][0] in ("SYM", "VAL"):
                    sym = rest[idx][1]
                    idx += 1
                args: list[str] = []
                attrs: dict[str, str] = {}
                loc = ""
                if idx < len(rest) and rest[idx] == ("PUNCT", "("):
                    end = idx + 1
                    while end < len(rest) and rest[end] != ("PUNCT", ")"):
                        end += 1
                    if end >= len(rest):
                        raise GirParseError(f"line {lno}: unclosed '(' in {op}")
                    inner = rest[idx + 1 : end]
                    k = 0
                    while k < len(inner):
                        itk, itv = inner[k]
                        if itk == "PUNCT" and itv == ",":
                            k += 1
                            continue
                        if itk in ("VAL", "ST"):
                            args.append(itv)
                            k += 1
                            while k < len(inner) and inner[k] != ("PUNCT", ","):
                                # skip sext/zext/byval/sret modifiers for core TV
                                if inner[k][1] in ("byval", "sret") and k + 1 < len(inner):
                                    k += 2
                                else:
                                    k += 1
                        else:
                            k += 1
                    tail = rest[end + 1 :]
                    _, attrs, _, loc = parse_attrs_and_args(tail)
                    attrs["passed"] = " ".join(v for k, v in inner if k not in ("VAL", "ST"))  # commas, sext, byval @S ...
                nodes.append(Node(res, op, args, attrs, set(), loc, sym=sym, raw_line=rtxt))
                continue

            if op == "exit":
                # exit K [, args...]
                if not rest or rest[0][0] != "NUM":
                    raise GirParseError(f"line {lno}: expected depth after exit")
                ek = parse_int_lit(rest[0][1])
                args, attrs, flags, loc = parse_attrs_and_args(rest[1:])
                nodes.append(Node(res, "exit", args, attrs, flags, loc, exit_k=ek, raw_line=rtxt))
                continue

            if op == "yield":
                args, attrs, flags, loc = parse_attrs_and_args(rest)
                nodes.append(Node(res, "exit", args, attrs, flags, loc, exit_k=0, raw_line=rtxt))
                continue

            if op == "else":
                # handled by 'if', push back not expected
                raise GirParseError(f"line {lno}: stray else")

            args, attrs, flags, loc = parse_attrs_and_args(rest)
            nodes.append(Node(res, op, args, attrs, flags, loc, raw_line=rtxt))
        raise GirParseError("unexpected EOF inside block")

    while i < len(raw_lines):
        lno, toks, rtxt = next_line()
        head = toks[0][1]
        if head == "gir":
            for tk, tv in toks[1:]:
                if tv.startswith("ptrbits=") or (tk == "WORD" and tv == "ptrbits"):
                    pass
            for k in range(1, len(toks)):
                if toks[k] == ("WORD", "ptrbits") and k + 2 < len(toks) and toks[k + 1] == ("PUNCT", "="):
                    mod.ptr_bits = parse_int_lit(toks[k + 2][1])
        elif head == "file":
            continue
        elif head == "trap":
            code = parse_int_lit(toks[1][1])
            ev = 0
            for k in range(2, len(toks)):
                if toks[k] == ("WORD", "exit") and k + 2 < len(toks) and toks[k + 1] == ("PUNCT", "="):
                    ev = parse_int_lit(toks[k + 2][1])
            mod.traps[code] = ev
        elif head == "disjoint":
            a, b = parse_int_lit(toks[1][1]), parse_int_lit(toks[2][1])
            mod.disjoint |= {(a, b), (b, a)}
        elif head == "struct":
            sname = toks[1][1]
            sz = 0
            for k in range(2, len(toks)):
                if toks[k] == ("WORD", "size") and k + 2 < len(toks) and toks[k + 1] == ("PUNCT", "="):
                    sz = parse_int_lit(toks[k + 2][1])
                if toks[k] == ("WORD", "align") and k + 2 < len(toks) and toks[k + 1] == ("PUNCT", "="):
                    mod.aligns[sname] = parse_int_lit(toks[k + 2][1])
            mod.structs[sname] = sz
        elif head == "data":
            dname = toks[1][1]
            raw = b""
            for tk, tv in toks[2:]:
                if tk == "STR":  # the bytes in hex
                    raw = bytes.fromhex(tv[1:-1])
            mod.data[dname] = raw
        elif head == "extern":
            mod.externs.add(toks[1][1])
        elif head == "func":
            fname = toks[1][1]
            # find params (...)
            pstart = 2
            pend = pstart + 1
            while pend < len(toks) and toks[pend] != ("PUNCT", ")"):
                pend += 1
            params: list[tuple[str, str, str]] = []
            inner = toks[pstart + 1 : pend]
            k = 0
            while k < len(inner):
                if inner[k] == ("PUNCT", ","):
                    k += 1
                    continue
                if inner[k][0] == "ST":
                    params.append((inner[k][1], "st", ""))
                    k += 1
                elif inner[k][0] == "VAL":
                    vn = inner[k][1]
                    vt = inner[k + 2][1]
                    k += 3
                    mod_str = ""
                    if k < len(inner) and inner[k][1] in ("byval", "sret"):
                        mod_str = f"{inner[k][1]} {inner[k + 1][1]}"
                        k += 2
                    params.append((vn, vt, mod_str))
                else:
                    k += 1
            ret_tys: list[str] = []
            fattrs: set[str] = set()
            k = pend + 1
            if k < len(toks) and toks[k] == ("ARROW", "->"):
                k += 1
                if toks[k] == ("PUNCT", "("):
                    k += 1
                    while k < len(toks) and toks[k] != ("PUNCT", ")"):
                        if toks[k] != ("PUNCT", ","):
                            ret_tys.append(toks[k][1])
                        k += 1
                    k += 1
            while k < len(toks) and toks[k] != ("PUNCT", "{"):
                if toks[k][0] == "WORD":
                    fattrs.add(toks[k][1])
                k += 1
            if toks[-1] != ("PUNCT", "{"):
                raise GirParseError(f"line {lno}: expected '{{' in func {fname}")
            body = parse_block()
            end_lno = raw_lines[i - 1][0] if i > 0 else lno
            fn_certs = [c for clno, c in all_certs if lno <= clno <= end_lno]
            mod.funcs[fname] = Func(fname, params, ret_tys, fattrs, body, fn_certs)
        else:
            raise GirParseError(f"line {lno}: unknown top-level keyword {head!r}")
    return mod


def one_value(fn: Func) -> int:
    """Leaves out the loop parameters and the results of regions that are one value whichever way they came; what
    asks for one asks for that value instead. How many went.

    Why that is right: let every value given for p, at the entry and by each `next` (or by each exit, for a
    result), be v, or p itself, or something shown equal to v before. Then p is v at the first round, and at
    every later one if it was so in the round before. v is taken only from a region around the one p belongs to:
    it stands still while the loop goes round, and is seen wherever p was."""
    home: dict[str, tuple] = {v: () for v, _, _ in fn.params}  # the regions a value lies in, outermost first
    given: dict[str, set[str]] = {}  # a parameter or result: what is given for it
    around: dict[str, tuple] = {}  # and the regions around the node it belongs to
    ends: list[tuple[Node, list[str]]] = []  # an exit or next, and the names it gives values for
    owners: list[Node] = []
    twice = False

    def name(v: str, at: tuple) -> None:
        nonlocal twice
        twice |= v in home
        home[v] = at

    def walk(nodes: list[Node], at: tuple, outer: list[Node]) -> None:
        for nd in nodes:
            if nd.op in ("exit", "next"):
                to = outer[-1 - nd.exit_k]
                names = [p for p, _, _ in to.params] if nd.op == "next" else [r.name for r in to.results]
                assert len(names) == len(nd.args), nd.raw_line
                ends.append((nd, names))
                for p, v in zip(names, nd.args):
                    given.setdefault(p, set()).add(v)
            for r in nd.results:
                name(r.name, at)
            arms = [nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)]
            if nd.op not in ("if", "block", "loop", "switch"):
                continue
            owners.append(nd)
            for r in nd.results:
                around[r.name] = at
            for i, arm in enumerate(arms):
                here = (*at, (len(owners), i))
                if i == 0:
                    for p, _, v in nd.params:
                        name(p, here)
                        given.setdefault(p, set()).add(v)
                        around[p] = at
                walk(arm, here, [*outer, nd])

    walk(fn.body, (), [])
    if twice:
        return 0
    is_: dict[str, str] = {}

    def of(v: str) -> str:
        while v in is_:
            v = is_[v]
        return v

    found = True
    while found:
        found = False
        for p, vs in given.items():
            if p in is_ or p.startswith("$"):
                continue
            rest = {of(v) for v in vs} - {p}
            if len(rest) == 1 and home[v := rest.pop()] == around[p][: len(home[v])]:
                is_[p], found = v, True

    for nd, names in ends:
        nd.args = [v for p, v in zip(names, nd.args) if p not in is_]
    for nd in owners:
        nd.results = [r for r in nd.results if r.name not in is_]
        nd.params = [(p, t, of(v)) for p, t, v in nd.params if p not in is_]

    def rename(nodes: list[Node]) -> None:
        for nd in nodes:
            nd.args = [of(v) for v in nd.args]
            nd.sym = of(nd.sym)  # calli: the address
            for arm in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)):
                rename(arm)

    rename(fn.body)
    return len(is_)


def fills(fn: Func, ptr_bits: int, timeout_ms: int) -> int:
    """Puts memset in the place of each loop shown to be one. How many there were.

    The body is run once, with a counter i of any value; what it does then is a set of ways, each with what has to
    hold for it. Shown by the solver, for some n and p made before the loop: from i <= n it goes round exactly when
    i < n; then i becomes i + 1 and it has written the bytes p + i * size up to p + (i + 1) * size, all with one
    value; else it leaves the loop with nothing written. By induction, i rounds have written the first i * size
    bytes from p on, and the loop ends at i = n. Taken as given: n * size bytes fit the address space, for the loop
    writes them all."""
    kinds: dict[str, str] = {v: t for v, t, _ in fn.params}
    known: dict[str, object] = {}
    is_: dict[str, str] = {}
    found = 0

    def collect(nodes: list[Node]) -> None:
        for nd in nodes:
            for r in nd.results:
                kinds[r.name] = r.ty
            if nd.op == "const" and kinds[nd.results[0].name] in TY_INT_BITS:
                known[nd.results[0].name] = bv_val(parse_int_lit(nd.args[0]), ty_bits(nd.results[0].ty, ptr_bits))
            for arm in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)):
                collect(arm)

    def show(claim) -> bool:
        s = z3.Solver()
        s.set("timeout", timeout_ms)
        s.add(z3.Not(claim))
        return s.check() == z3.unsat

    class Other(Exception):
        """Not a loop of this kind."""

    def ways(nodes: list[Node], env: dict, when, wrote: tuple, outer: int):
        """(what holds, what was written, regions left or -1 for next, values given) for each way through nodes."""
        for k, nd in enumerate(nodes):
            op, _, sub = nd.op.partition(".")
            if op in ("exit", "next"):
                yield when, wrote, -1 if op == "next" else nd.exit_k, [env.get(a) for a in nd.args if not a.startswith("$")]
                return
            if op in ("if", "block"):
                arms = [(when, nd.body)]
                if op == "if":
                    c = env[nd.args[0]] == 1
                    arms = [(z3.And(when, c), nd.body), (z3.And(when, z3.Not(c)), nd.else_body)]
                names = [r.name for r in nd.results if r.ty != "st"]
                for cond, arm in arms:
                    for w, wr, out, vals in ways(arm, dict(env), cond, wrote, outer + 1):
                        if out == 0:
                            yield from ways(nodes[k + 1 :], env | dict(zip(names, vals)), w, wr, outer)
                        else:
                            yield w, wr, out if out < 0 else out - 1, vals
                return
            if op == "store" and "volatile" not in nd.flags:
                wrote = (*wrote, (env[nd.args[0]], env[nd.args[1]]))
            elif op in ("add", "mul", "shl", "ptradd", "icmp", "zext") and not nd.flags:
                a = [env[v] for v in nd.args if not v.startswith("$")]
                w = ty_bits(nd.results[0].ty, ptr_bits)
                env[nd.results[0].name] = {
                    "add": lambda: a[0] + a[1], "ptradd": lambda: a[0] + a[1], "mul": lambda: a[0] * a[1],
                    "shl": lambda: a[0] << a[1], "zext": lambda: z3.ZeroExt(w - a[0].size(), a[0]),
                    "icmp": lambda: z3.If(eval_icmp(sub, a[0], a[1]), bv_val(1, 1), bv_val(0, 1)),
                }[op]()
            elif op not in ("const", "fact", "readable"):
                raise Other
        raise Other

    def one(nd: Node, seen: set[str]) -> list[Node]:
        vals = [p for p in nd.params if p[1] != "st"]
        if len(vals) != 1 or len(nd.params) != 2 or vals[0][1] not in TY_INT_BITS or ty_bits(vals[0][1], ptr_bits) != ptr_bits:
            raise Other
        i = z3.BitVec("i", ptr_bits)
        env = {v: known.get(v, z3.BitVec(f"v{v}", ty_bits(t, ptr_bits))) for v, t in kinds.items() if t in TY_INT_BITS or t == "ptr"}
        env = {v: x for v, x in env.items() if v in seen or v in known} | {vals[0][0]: i}
        try:
            got = list(ways(nd.body, env, z3.BoolVal(True), (), 0))
        except (KeyError, AttributeError, TypeError):  # a value of another kind
            raise Other from None
        if not show(env[vals[0][2]] == 0) or any(out > 0 for _, _, out, _ in got):
            raise Other
        text = "".join(map(repr, [nd, *nd.body]))
        near = [v for v in sorted(seen) if v in env and f"'{v}'" in text]
        for n in (v for v in near if kinds[v] == vals[0][1]):
            can = [g for g in got if not show(z3.Not(z3.And(g[0], z3.ULE(i, env[n]))))]  # the others are never taken
            round_, leave = [g for g in can if g[2] < 0], [g for g in can if g[2] == 0]
            if len(round_) != 1 or len(round_[0][1]) != 1 or any(g[1] for g in leave):
                continue
            when, ((at, v),), _, (nxt,) = round_[0]
            size = v.size() // 8
            byte = z3.simplify(z3.Extract(7, 0, v))
            if v.size() % 8 or not z3.is_bv_value(byte) or not show(v == z3.Concat(*[byte] * size) if size > 1 else v == byte):
                continue
            start = z3.simplify(z3.substitute(at, (i, bv_val(0, ptr_bits))))
            if not show(z3.Implies(z3.ULE(i, env[n]), when == z3.ULT(i, env[n]))):
                continue
            for p in (v for v in near if kinds[v] == "ptr" and show(env[v] == start)):
                if not show(z3.Implies(z3.And(when, z3.ULE(i, env[n])), z3.And(nxt == i + 1, at == start + i * size))):
                    continue
                for r, vs in zip([r.name for r in nd.results if r.ty != "st"], zip(*(g[3] for g in leave))):
                    for o in [n, *near]:
                        if all(x is not None and x.size() == env[o].size() for x in vs) and all(
                                show(z3.Implies(z3.And(g[0], i == env[n]), x == env[o])) for g, x in zip(leave, vs)):
                            is_[r] = o
                            break
                    else:
                        raise Other
                st = [q for q in nd.params if q[1] == "st"][0][2]
                k, ty = found, vals[0][1]
                return parse_gir(f"""gir 1 ptrbits={ptr_bits}
func @f({p}: ptr, {n}: {ty}, {st}) -> (st) {{
  %fill_size{k}: {ty} = const {size}
  %fill_bytes{k}: {ty} = mul {n}, %fill_size{k}
  %fill_byte{k}: i8 = const {byte.as_long()}
  {[r.name for r in nd.results if r.ty == "st"][0]} = memset {p}, %fill_byte{k}, %fill_bytes{k}, {st}
}}""").funcs["@f"].body
        raise Other

    def walk(nodes: list[Node], seen: set[str]) -> None:
        nonlocal found
        at = 0
        while at < len(nodes):
            nd = nodes[at]
            if nd.op == "loop":
                try:
                    nodes[at : at + 1] = one(nd, seen)
                    found += 1
                    continue
                except Other:
                    pass
            for arm in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)):
                walk(arm, seen | {p for p, _, _ in nd.params})
            seen = seen | {r.name for r in nd.results}
            at += 1

    def rename(nodes: list[Node]) -> None:
        for nd in nodes:
            nd.args = [is_.get(v, v) for v in nd.args]
            nd.sym = is_.get(nd.sym, nd.sym)
            nd.params = [(p, t, is_.get(v, v)) for p, t, v in nd.params]
            for arm in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)):
                rename(arm)

    collect(fn.body)
    walk(fn.body, {v for v, _, _ in fn.params})
    rename(fn.body)
    return found


APART: set[tuple[int, int]] = set()


def rounds_apart(size: int, pb: int, timeout_ms: int, show) -> None:
    """Shows, for any numbers: where rounds j and k are two of m, and rows of m * size bytes at p and q do not go past
    the end of the address space, and p is q or p + m * size <= q, the bytes p + j * size .. and q + k * size .. are
    apart, and so with p and q changed over. In steps, the products first, for sums are easy without them."""
    if (size, pb) in APART:
        return
    j, k, m, p, q, x, y, end = z3.BitVecs("j k m p q x y end", pb)
    most, step = bv_val((1 << pb) // size - 1, pb), bv_val(size, pb)
    show(z3.And(z3.ULE(j * step, m * step - step), z3.UGE(m * step, step)), z3.ULE(m, most), z3.ULT(j, m))
    show(z3.And(z3.UGE(k * step, j * step), z3.UGE(k * step - j * step, step)), z3.ULE(k, most), z3.ULT(j, k))
    # x and y stand for j * size and k * size
    in_ = [z3.UGE(end, step), z3.ULE(x, end - step), z3.ULE(y, end - step), z3.ULE(p, ~end), z3.ULE(q, ~end)]

    def apart_(a, b):
        return z3.And(z3.UGE(a - b, step), z3.UGE(b - a, step))
    show(apart_(p + x, p + y), *in_, z3.ULE(x, y), z3.UGE(y - x, step))
    # p + x + size <= p + end <= q <= q + y, none of which goes past the end
    show(z3.And(z3.ULE(p + x, p + end - step), z3.UGE(p + end, step)), *in_)
    show(z3.ULE(q, q + y), *in_)
    a, b, c = z3.BitVecs("a b c", pb)
    show(apart_(a, b), z3.UGE(c, step), z3.ULE(a, c - step), z3.ULE(c, b), z3.ULE(b, bv_val(-1, pb) - step))
    show(z3.ULE(q + y, bv_val(-1, pb) - step), *in_)
    APART.add((size, pb))


def sums_named(fs: list) -> list:
    """The formulas fs with a new variable for the sum of variables that is a part of the most longer sums, as a - b
    in j + a - b, which the solver does not see is there again. No more and no less is claimed: with d for a - b, a is
    d + b, and a goes through all numbers just when d does, whatever b is. One sum only: a second makes the first long."""
    fs = [z3.simplify(f) for f in fs]
    sums, seen, todo = [], set(), list(fs)
    while todo:
        e = todo.pop()
        if e.get_id() in seen:
            continue
        seen.add(e.get_id())
        todo += e.children()
        if z3.is_app_of(e, z3.Z3_OP_BADD):
            of = {}
            for t in e.children():
                times = z3.is_app_of(t, z3.Z3_OP_BMUL) and t.num_args() == 2 and z3.is_bv_value(t.arg(0))
                by, x = (t.arg(0).as_long(), t.arg(1)) if times else (1, t)
                of[x.get_id()] = by, x
            sums.append((e, of))
    most, best = 0, None
    for e, of in sums:
        if not all(z3.is_const(x) and not z3.is_bv_value(x) for _, x in of.values()):
            continue
        once = next(((by, x) for by, x in of.values() if by in (1, (1 << e.size()) - 1)), None)
        longer = sum(len(o) > len(of) and all(k in o and o[k][0] == by for k, (by, _) in of.items()) for _, o in sums)
        if once and longer > most:
            most, best = longer, (e, *once)
    if best is None:
        return fs
    e, by, x = best
    d, rest = z3.BitVec(f"sum!{e.get_id()}", e.size()), z3.simplify(e - by * x)
    return [z3.simplify(z3.substitute(f, (x, d - rest if by == 1 else rest - d))) for f in fs]


def undone(fn: Func, mod: Module, timeout_ms: int) -> int:
    """Takes out the rounds of a loop done ahead of it, 16 bytes at a time, where shown to be rounds of that loop.
    How many such parts there were.

    The text is `if go { ahead } else { nothing }` and then a loop L that begins with what the if gives. The arm
    `ahead` is a memcpy or a loop over lanes, and the claim is that it leaves what L does after m rounds from where
    the other arm begins it, with m the difference of a parameter of L that grows by 1. So the if can be left out
    for its other arm: L goes the m rounds itself. Shown by the solver, for any numbers with go:

    1. in any round j < m of L nothing but the way to `next` can be taken, and each parameter is then its first
       value plus j times a step, or one that is gathered, whatever it holds;
    2. the k-th access of round j is at the k-th access of round 0 plus j * size;
    3. a write of one round touches no byte that another round j' < m reads or writes, or their classes are stated
       disjoint. So whole rounds can be done access by access: the k-th of several rounds, then the next one's;
    4. the lane loop goes round for q = 0, per, 2 * per .. up to m, and its k-th access is the k-th of the rounds
       q .. q + per - 1, lane e that of round q + e, and it asks for no
       more alignment; each lane stored is what that round stores;
    5. with G what the arm makes of the lanes gathered: G of the first lanes is the first value, and G after a
       lane round is what the `per` rounds make of G before it.

    Taken as given: the bytes a row of m rounds reads or writes do not go past the end of the address space, for L
    goes all those rounds."""
    pb = mod.ptr_bits
    kinds: dict[str, str] = {v: t for v, t, _ in fn.params}
    is_: dict[str, str] = {}
    found = 0

    class Other(Exception):
        """Not a part of this kind."""

    def arms_of(nd: Node) -> list[list[Node]]:
        return [nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)]

    def collect(nodes: list[Node]) -> None:
        for nd in nodes:
            kinds.update({r.name: r.ty for r in nd.results} | {p: t for p, t, _ in nd.params})
            for arm in arms_of(nd):
                collect(arm)

    def show(claim, *given) -> None:
        asked = [*given, z3.Not(claim)]
        # first with products left unknown, and first with a name for a sum that is there again
        for way in (lambda: map(blurred, sums_named(asked)), lambda: map(blurred, asked), lambda: sums_named(asked), lambda: asked):
            s = z3.Solver()
            s.set("timeout", timeout_ms)
            s.add(*way())
            if s.check() == z3.unsat:
                return
        raise Other

    def free(name: str):
        return z3.BitVec(f"u{name}", ty_bits(kinds[name], pb))

    pure = {"const", "add", "sub", "mul", "and", "or", "xor", "shl", "shr", "ptradd", "icmp", "select", "zext", "sext", "trunc",
            "bitcast", "addo", "subo", "mulo", "splat", "extract", "vicmp", "ctz"}

    def is_pure(nd: Node) -> bool:
        return nd.op.partition(".")[0] in pure and not any(b for b in arms_of(nd))

    def run(nd: Node, env: dict) -> None:
        if nd.op == "mulo.u" and kinds[nd.args[0]] != "i128":  # the product, and whether its upper half is 0, by itself
            a, b = sorted((env[v] for v in nd.args), key=lambda x: x.get_id())
            by = next((v.as_long() for v in map(z3.simplify, (a, b)) if z3.is_bv_value(v)), None)
            x = b if z3.is_bv_value(z3.simplify(a)) else a
            top = (1 << a.size()) - 1
            over = (z3.UGT(x, top // by) if by else z3.BoolVal(False)) if by is not None else unknown_fn("high_mul", [a, b], a.sort()) != 0
            env.update(zip([r.name for r in nd.results], (a * b, z3.If(over, bv_val(1, 1), bv_val(0, 1)))))
            return
        no = z3.BoolVal(False)
        st = ExecState(env, dict(kinds), None, no, bv_val(0, 32), no, [], no, {}, no, [])
        exec_nodes([nd], st, pb, [0], [], mod=Module(ptr_bits=pb))
        env.update(st.env)

    def ways(nodes: list[Node], env: dict, when: tuple, seen: tuple):
        """(conditions, accesses, regions left, -1 for next or None for a trap, values given), each way through."""
        for k, nd in enumerate(nodes):
            op = nd.op.partition(".")[0]
            if op in ("exit", "next"):
                yield when, seen, -1 if op == "next" else nd.exit_k, [env[a] for a in nd.args if kinds.get(a, "st") != "st"]
                return
            if op in ("if", "block"):
                c = env[nd.args[0]] == 1 if op == "if" else None
                names = [r.name for r in nd.results if r.ty != "st"]
                for cond, arm in [((), nd.body)] if op == "block" else [((c,), nd.body), ((z3.Not(c),), nd.else_body)]:
                    for w, s, out, vals in ways(arm, dict(env), (*when, *cond), seen):
                        if out == 0:
                            yield from ways(nodes[k + 1 :], env | dict(zip(names, vals)), w, s)
                        else:
                            yield w, s, out if out is None or out < 0 else out - 1, vals
                return
            if op == "trapif":
                c = env[nd.args[0]] == 1
                yield (*when, c), seen, None, []
                when = (*when, z3.Not(c))
            elif op in ("load", "store"):
                if "volatile" in nd.flags:
                    raise Other
                puts = op == "store"
                v = nd.args[1] if puts else nd.results[0].name
                if not puts:
                    env[v] = free(v)
                seen = (*seen, (puts, env[nd.args[0]], env[v], parse_int_lit(nd.attrs.get("class", "0")), parse_int_lit(nd.attrs.get("align", "1"))))
            elif is_pure(nd):
                run(nd, env)
            elif op not in ("fact", "readable"):
                raise Other
        raise Other

    def ahead(arm: list[Node], env: dict) -> tuple[list[Node], Node, list[Node], list[str]]:
        big = [k for k, nd in enumerate(arm) if nd.op in ("loop", "memcpy")]
        if len(big) != 1 or arm[-1].op != "exit" or arm[-1].exit_k or not all(is_pure(nd) for k, nd in enumerate(arm[:-1]) if k != big[0]):
            raise Other
        return arm[: big[0]], arm[big[0]], arm[big[0] + 1 : -1], arm[-1].args

    def leave_out(nd: Node, other: list[Node], nodes: list[Node], at: int, are: dict, env: dict) -> None:
        is_.update(zip([r.name for r in nd.results], other[-1].args))
        env.update(are)
        nodes[at : at + 1] = other[:-1]

    def looked(work: Node, after: list[Node], loop: Node, env: dict, start: dict, ends: dict, given: list, live: list) -> None:
        """The arm looks for a byte with lanes and changes nothing: it leaves the parameter i of L that grows by 1
        further on. In any round of it, from any i: each number L would have between this i and the one it goes on or
        ends with is one with which L goes round, the bytes being those that lie there; i grows; and it reads what is
        stated `readable` alone. By induction L comes from where it begins to where the arm ends, and only reads."""
        mem = z3.Array("bytes_there", z3.BitVecSort(pb), z3.BitVecSort(8))
        i, i0 = work.params[0][0], work.params[0][2]
        moved = [p for p in start if not z3.eq(z3.simplify(ends[p]), z3.simplify(start[p]))]
        if after or len(moved) != 1 or not z3.eq(ends[moved[0]], free(work.results[0].name)):
            raise Other
        n = moved[0]
        show(env[i0] == start[n], *given)
        env = env | {i: free(i)}

        def there(seen: tuple) -> list:
            """What the loads of a way give: the bytes at their places."""
            swap: list = []
            for puts, addr, v, _, _ in seen:
                if puts:
                    raise Other
                at = z3.simplify(z3.substitute(addr, *swap))
                got = [z3.Select(mem, z3.simplify(at + k)) for k in reversed(range(v.size() // 8))]
                swap.append((v, z3.Concat(*got) if len(got) > 1 else got[0]))
            return swap

        for when, seen, out, got in ways(work.body, dict(env), (), ()):
            if out is None or out > 0:
                raise Other
            swap = there(seen)
            holds = [*given, *(z3.substitute(w, *swap) for w in when)]
            to = z3.substitute(got[0], *swap)
            for _, addr, v, _, align in seen:
                if align != 1:
                    raise Other
                show(z3.Or(*(within(addr, v.size() // 8, p, k) for p, k in live)), *holds)
            far = to - env[i]
            show(z3.ULE(far, 16), *holds)
            if out < 0:
                show(z3.UGT(to, env[i]), *holds)
            for e in range(16):
                here = [*holds, z3.UGT(far, e)]
                state = start | {n: env[i] + e}
                for w, reads, on, gives in ways(loop.body, env | state, (), ()):
                    swap2 = there(reads)
                    w = [z3.substitute(c, *swap2) for c in w]
                    if on != -1:
                        show(z3.BoolVal(False), *here, *w)
                        continue
                    for p, v in zip(start, gives):
                        show(z3.substitute(v, *swap2) == (state[p] + 1 if p == n else state[p]), *here, *w)

    def one(nodes: list[Node], at: int, env: dict, held: list, live: list) -> None:
        nd, outer = nodes[at], env
        to = next((k for k in range(at + 1, len(nodes)) if not is_pure(nodes[k])), None)
        if to is None or nodes[to].op != "loop":
            raise Other
        loop, between = nodes[to], nodes[at + 1 : to]
        go = env[nd.args[0]] == 1
        arm, other = nd.body, nd.else_body
        if not any(n.op in ("loop", "memcpy") for n in arm):
            go, arm, other = z3.Not(go), other, arm
        if not other or other[-1].op != "exit" or other[-1].exit_k or not all(is_pure(n) for n in other[:-1]):
            raise Other
        # what the if gives is asked for by nothing but what the loop begins with
        given = {r.name for r in nd.results}
        for n in between:
            if given & set(n.args):
                given |= {r.name for r in n.results}
        inner = set(map(id, between))

        def used(ns: list[Node]) -> bool:
            return any((id(n) not in inner and given & set(n.args)) or (n is not loop and given & {v for _, _, v in n.params})
                       or n.sym in given or any(used(b) for b in arms_of(n)) for n in ns)
        if used(fn.body):
            raise Other
        before, work, after, gives = ahead(arm, env)
        env = dict(env)
        for n in between:
            if not any(r.name in given for r in n.results):
                run(n, env)
        # the state goes through: the arms, the work and the loop have one each
        state = nd.results[-1]
        came = [v for _, t, v in loop.params if t == "st"]
        if state.ty != "st" or came != [state.name] or not (work.results and work.results[-1].ty == "st" and gives[-1] == work.results[-1].name):
            raise Other
        if other[-1].args[-1] != (work.args[-1] if work.op == "memcpy" else [v for _, t, v in work.params if t == "st"][-1]):
            raise Other

        fast, slow = dict(env), dict(env)
        for n in before:
            run(n, fast)
        for n in other[:-1]:
            run(n, slow)
        named = [r.name for r in nd.results[:-1]]
        off = None
        if work.op == "loop":
            for r in work.results[:-1]:
                fast[r.name] = free(r.name)
        for n in after:
            run(n, fast)

        def begun(vals: dict, args: list[str]) -> dict:
            e = env | dict(zip(named, (vals[a] for a in args)))
            for n in between:
                run(n, e)
            return {p: e[v] for p, t, v in loop.params if t != "st"}
        ends, start = begun(fast, gives), begun(slow, other[-1].args)

        if work.op == "loop" and [t for _, t, _ in work.params] == [f"i{pb}", "st"] and not count_ops_in_nodes(work.body, "store"):
            looked(work, after, loop, fast, start, ends, [go, *held], live)
            leave_out(nd, other, nodes, at, dict(zip(named, (slow[v] for v in other[-1].args))), outer)
            return

        # 1: a round of L from any state, and which of its parameters count
        any_ = env | {p: free(p) for p in start}
        nexts = [w for w in ways(loop.body, dict(any_), (), ()) if w[2] == -1]
        params = list(start)
        step: dict[str, int] = {}
        for i, p in enumerate(params):
            for w in nexts[:1]:
                by = z3.simplify(w[3][i] - any_[p])
                if z3.is_bv_value(by):
                    step[p] = by.as_long()
        ones = [p for p in params if step.get(p) == 1]
        if not ones:
            raise Other
        m = z3.simplify(ends[ones[0]] - start[ones[0]])
        j, j2, q = z3.BitVecs("j j2 q", pb)

        def round_(n, more: dict) -> dict:
            return env | {p: start[p] + n * bv_val(step[p], start[p].size()) if p in step else more.get(p, any_[p]) for p in params}
        if any(start[p].size() != pb for p in step):
            raise Other
        here = [go, z3.ULT(j, m)]
        way = None
        for w in ways(loop.body, round_(j, {}), (), ()):
            try:
                show(z3.BoolVal(False), *here, *w[0])
            except Other:
                if way is not None or w[2] != -1:
                    raise
                way = w
        if way is None:  # no round goes on, so the arm must be one that is never taken
            show(z3.Not(go))
            leave_out(nd, other, nodes, at, dict(zip(named, (slow[v] for v in other[-1].args))), outer)
            return
        rows = way[1]
        for i, p in enumerate(params):
            if p in step:
                show(way[3][i] == start[p] + (j + 1) * step[p], *here)
        # 2
        size = rows[0][2].size() // 8 if rows else 0
        if size not in (1, 2, 4, 8) or any(r[2].size() != 8 * size for r in rows):
            raise Other
        zero = bv_val(0, pb)
        first = [z3.simplify(z3.substitute(r[1], (j, zero))) for r in rows]
        for r, f in zip(rows, first):
            show(r[1] == f + j * size, *here)
        fits = [z3.ULE(m, bv_val((1 << pb) // size - 1, pb)), *(z3.ULE(f, bv_val(-1, pb) - m * size) for f in first)]
        # 3: the rows are one, or one ends before the other begins
        rounds_apart(size, pb, timeout_ms, show)
        end = m * size
        for a, (puts, _, _, cls, _) in enumerate(rows):
            for b, (_, _, _, cls2, _) in enumerate(rows):
                if puts and (cls, cls2) not in mod.disjoint:
                    show(z3.Or(first[a] == first[b], z3.ULE(first[a] + end, first[b]), z3.ULE(first[b] + end, first[a])), go)
        # what the arm leaves in the parameters that count
        for p in params:
            if p in step:
                show(ends[p] == start[p] + m * step[p], go)
        gathered = [p for p in params if p not in step]
        if work.op == "memcpy":
            to_, from_, n = (fast[a] for a in work.args[:3])
            if gathered or [r[0] for r in rows] != [False, True]:
                raise Other
            show(z3.And(rows[1][2] == rows[0][2], to_ == first[1], from_ == first[0], n == m * size), *here)
            show(n == m * size, go)
        else:
            # 4
            per = 16 // size
            vals = [(p, v) for p, t, v in work.params if t != "st"]
            accs = [r.name for r in work.results[:-1]]
            off, acc = vals[0][0], [p for p, _ in vals[1:]]
            if len(acc) != len(accs) or [kinds[p] for p in acc] != [kinds[r] for r in accs]:
                raise Other
            show(fast[vals[0][1]] == 0, go)
            show(z3.And(z3.URem(m, bv_val(per, pb)) == 0, z3.UGE(m, per)), go)
            at_q = [go, z3.URem(q, bv_val(per, pb)) == 0, z3.ULT(q, m), *fits]
            for leaves, seen, out, got in ways(work.body, fast | {p: free(p) for p in acc} | {off: q * size}, (), ()):
                if out is None or out > 0 or [(s[0], s[3]) for s in seen] != [(r[0], r[3]) for r in rows] or any(s[4] > r[4] for s, r in zip(seen, rows)):
                    raise Other
                show((q + per == m) if out == 0 else z3.And(q + per != m, got[0] == (q + per) * size), *at_q, *leaves)
                new = got if out == 0 else got[1:]
                reads = [[z3.Extract(8 * size * (e + 1) - 1, 8 * size * e, s[2]) for e in range(per)] for s in seen]
                for s, f in zip(seen, first):
                    if s[2].size() != 128:
                        raise Other
                    show(s[1] == f + q * size, *at_q)

                def after_(names: list[str], vs: list) -> dict:
                    sub = [(free(a), v) for a, v in zip(names, vs)]
                    return {p: z3.substitute(ends[p], *sub) for p in gathered}
                now = after_(accs, [free(p) for p in acc])
                for e in range(per):
                    swap = [(r[2], reads[k][e]) for k, r in enumerate(rows) if not r[0]] + [(j, q + e)] + [(any_[p], now[p]) for p in gathered]
                    for k, r in enumerate(rows):
                        if r[0]:
                            show(reads[k][e] == z3.substitute(r[2], *swap), *at_q)
                    now = {p: z3.substitute(way[3][params.index(p)], *swap) for p in gathered}
                # 5
                for p, v in after_(accs, new).items():
                    show(v == now[p], *at_q, *leaves)
                for p, v in after_(accs, [fast[v] for _, v in vals[1:]]).items():
                    show(v == start[p], go)
        leave_out(nd, other, nodes, at, dict(zip(named, (slow[v] for v in other[-1].args))), outer)

    def comes_to(nodes: list[Node], depth: int = 0) -> bool:
        """Whether some way through this arm goes on after the node the arm is of."""
        return any((n.op == "exit" and n.exit_k == depth) or any(comes_to(b, depth + 1) for b in arms_of(n)) for n in nodes)

    def walk(nodes: list[Node], env: dict, held: list, live: list) -> None:
        """`held`: what is so at this place. `live`: what is stated readable here."""
        nonlocal found
        at = 0
        while at < len(nodes):
            nd = nodes[at]
            if nd.op == "if" and any(n.op in ("loop", "memcpy") for n in [*nd.body, *nd.else_body]):
                try:
                    one(nodes, at, env, held, live)
                    found += 1
                    continue
                except (Other, KeyError, z3.Z3Exception):
                    pass
            lost = frees(mod, nd)
            asks = (env[nd.args[0]] == 1, env[nd.args[0]] != 1) if nd.op in ("if", "trapif") else ()
            for arm in arms_of(nd):
                more = [asks[arm is nd.else_body]] if nd.op == "if" else []
                walk(arm, env | {p: free(p) for p, t, _ in nd.params if t != "st"}, held + more, [] if lost and nd.op == "loop" else live)
            if nd.op == "trapif":
                held = [*held, asks[1]]
            if nd.op == "if" and comes_to(nd.body) != comes_to(nd.else_body):
                held = [*held, asks[comes_to(nd.else_body)]]
            if lost:
                live = []
            if nd.op == "readable":
                live = [*live, tuple(env[a] for a in nd.args)]
            if is_pure(nd):
                run(nd, env)
            else:
                env.update({r.name: free(r.name) for r in nd.results if r.ty != "st"})
            at += 1

    def rename(nodes: list[Node]) -> None:
        for nd in nodes:
            nd.args = [is_.get(v, v) for v in nd.args]
            nd.params = [(p, t, is_.get(v, v)) for p, t, v in nd.params]
            for arm in arms_of(nd):
                rename(arm)

    def any_ahead(nodes: list[Node]) -> bool:
        return any((nd.op == "if" and any(n.op in ("loop", "memcpy") for n in [*nd.body, *nd.else_body]) and any(n.op == "loop" for n in nodes[k + 1 :]))
                   or any(any_ahead(arm) for arm in arms_of(nd)) for k, nd in enumerate(nodes))

    if not any_ahead(fn.body):
        return 0
    collect(fn.body)
    walk(fn.body, {v: free(v) for v, t, _ in fn.params if t != "st"}, [], [])
    rename(fn.body)
    return found


# ---------------------------------------------------------------------------
# Certificate checker (independent drop: vs removed trapif count)
# ---------------------------------------------------------------------------

def count_ops_in_nodes(nodes: list[Node], target: str) -> int:
    c = 0
    for nd in nodes:
        if nd.op == target:
            c += 1
        c += count_ops_in_nodes(nd.body, target)
        c += count_ops_in_nodes(nd.else_body, target)
        for _, cb in nd.cases:
            c += count_ops_in_nodes(cb, target)
        c += count_ops_in_nodes(nd.default_body, target)
    return c


def check_drops(before: Module, after: Module, drops: str) -> tuple[bool, str]:
    """The checks gone from each function are as many as the lines `lowend opt --no-pass inline --drops`
    wrote for it: neither count is taken from the other. (Inlining copies checks, so it is left off.)"""
    said: dict[str, int] = {}
    for line in drops.splitlines():
        m = re.fullmatch(r'drop: (@(?:"(?:[^"\\\\]|\\\\.)*"|\S+)) trapif code=\d+(?: at .+?)?: .+', line)
        if not m:
            return False, f"check-certs: FAIL\n  not a drop: line: {line}"
        said[m[1]] = said.get(m[1], 0) + 1
    msgs = [f"a drop: line names {f}, which BEFORE does not have" for f in said if f not in before.funcs]
    for fname, bf in before.funcs.items():
        if fname not in after.funcs:
            msgs.append(f"{fname}: missing in AFTER")
            continue
        gone = count_ops_in_nodes(bf.body, "trapif") - count_ops_in_nodes(after.funcs[fname].body, "trapif")
        if gone != said.get(fname, 0):
            msgs.append(f"{fname}: {gone} trapif(s) gone, {said.get(fname, 0)} drop: line(s)")
    if msgs:
        return False, "check-certs: FAIL\n  " + "\n  ".join(msgs)
    return True, f"check-certs: ok ({sum(said.values())} dropped)"


def check_certs(before: Module, after: Module) -> tuple[bool, str]:
    msgs = []
    ok = True
    for fname, bf in before.funcs.items():
        if fname not in after.funcs:
            msgs.append(f"{fname}: missing in AFTER")
            ok = False
            continue
        af = after.funcs[fname]
        b_cnt = count_ops_in_nodes(bf.body, "trapif")
        a_cnt = count_ops_in_nodes(af.body, "trapif")
        if a_cnt < b_cnt:
            removed = b_cnt - a_cnt
            certs = len(af.drop_certs)
            if certs < removed:
                msgs.append(f"{fname}: removed {removed} trapif(s) but only {certs} drop: certificate(s)")
                ok = False
    if ok:
        return True, "check-certs: ok"
    return False, "check-certs: FAIL\n  " + "\n  ".join(msgs)


# ---------------------------------------------------------------------------
# Checks left out: AFTER is BEFORE without some `trapif`, and none of those can fire
# ---------------------------------------------------------------------------

def without_checks(before: list[Node], after: list[Node], same: dict[str, str], gone: dict[int, str]) -> str | None:
    """Whether AFTER's nodes are BEFORE's, in order, but for checks that are left out: their ids go to `gone`, and the
    state goes straight through them. `x rem.u n` may be missing too, x in its place ("below" in `gone`), or stand there
    as `x == n ? 0 : x` ("most"). `same`: what each value of AFTER is called in BEFORE. None, or what differs."""
    def named(v: str) -> str:
        return same.get(v, v)

    k = 0
    through: dict[str, str] = {}  # a state after a check that is gone -> the one before it

    def state(v: str) -> str:
        while v in through:
            v = through[v]
        return v

    for b in before:
        a = after[k] if k < len(after) else None
        alike = a is not None and (a.op, a.attrs, a.flags, a.sym, a.exit_k) == (b.op, b.attrs, b.flags, b.sym, b.exit_k) \
            and [named(x) for x in a.args] == [state(x) for x in b.args] and [r.ty for r in a.results] == [r.ty for r in b.results] \
            and [(t, i and named(i)) for _, t, i in a.params] == [(t, i and state(i)) for _, t, i in b.params]
        if not alike:
            if b.op in ("rem.u", "rem.u.nt"):
                x, n = b.args[:2]
                if len(b.args) > 2:  # one that may trap has the state go through
                    through[b.results[1].name] = state(b.args[2])
                q = after[k : k + 3]
                if [nd.op for nd in q] == ["icmp.eq", "const", "select"] and [named(v) for v in q[0].args] == [x, n] \
                        and parse_int_lit(q[1].args[0]) == 0 and q[2].args[:2] == [q[0].results[0].name, q[1].results[0].name] \
                        and named(q[2].args[2]) == x and q[2].results[0].ty == b.results[0].ty:
                    gone[id(b)] = "most"
                    same[q[2].results[0].name] = b.results[0].name
                    k += 3
                else:
                    gone[id(b)] = "below"
                    through[b.results[0].name] = state(x)
                continue
            if b.op != "trapif":
                return f"{b.raw_line.strip() or b.op!r} is not in AFTER as it was"
            gone[id(b)] = "never"
            through[b.results[0].name] = state(b.args[1])
            continue
        k += 1
        same.update((x.name, y.name) for x, y in zip(a.results, b.results))
        same.update((x, y) for (x, _, _), (y, _, _) in zip(a.params, b.params))
        if [c for c, _ in a.cases] != [c for c, _ in b.cases]:
            return "a switch has other cases"
        for x, y in zip([a.body, a.else_body, a.default_body, *(c for _, c in a.cases)], [b.body, b.else_body, b.default_body, *(c for _, c in b.cases)]):
            for n in y:  # a state that went through a check outside goes in as what it was
                spread(n, through)
            why = without_checks(y, x, same, gone)
            if why:
                return why
    return None if k == len(after) else "AFTER has more nodes"


def spread(nd: Node, through: dict[str, str]) -> None:
    """Puts the state before a check that is gone in place of the one after it, in nd and all inside it."""
    def state(v):
        while v in through:
            v = through[v]
        return v

    nd.args = [state(x) for x in nd.args]
    nd.params = [(n, t, i and state(i)) for n, t, i in nd.params]
    for inner in (nd.body, nd.else_body, nd.default_body, *(c for _, c in nd.cases)):
        for n in inner:
            spread(n, through)


class CannotFire:
    """Shows of the checks in `gone` that none fires in any run of fn, by one walk along the text that keeps what
    holds at each place: what every check passed and every `if` taken says of its condition, what facts state, how
    each value is made. A load, a call and a float give anything. Of what a loop carries, and of what a region
    gives, it is guessed that it is at most, or below, a value from before that something in the function is compared
    with; a guess that one way in does not bear out is dropped and the walk begun again, until all are borne out.
    A guess is used only behind the place that establishes it, as in relate_loops."""

    def __init__(self, mod: Module, fn: Func, gone: dict[int, str], timeout_ms: int):
        self.mod, self.fn, self.gone, self.ms = mod, fn, gone, timeout_ms
        self.false: set[tuple] = set()  # the guesses dropped
        self.guessed: set[str] = set()  # the values something was ever guessed of
        self.within: dict[int, list] = {}  # by loop: what is compared in it
        self.tops = self.collect(fn.body)  # (a, b): compared in the loop one is in, or in the function

    def collect(self, nodes: list[Node]) -> list[tuple[str, str]]:
        out = []
        for nd in nodes:
            if nd.op.startswith("icmp."):
                out += [(nd.args[0], nd.args[1]), (nd.args[1], nd.args[0])]
            if nd.op.startswith("rem.u"):
                out.append((nd.args[1], nd.results[0].name))
            mine = [t for inner in (nd.body, nd.else_body, nd.default_body, *(c for _, c in nd.cases)) for t in self.collect(inner)]
            if nd.op == "loop":
                self.within[id(nd)] = mine
            out += mine
        return out

    def bits(self, ty: str) -> int:
        return ty_bits(ty, self.mod.ptr_bits)

    def fresh(self, name: str, ty: str):
        self.env[name] = z3.FreshConst(z3.BitVecSort(self.bits(ty)), name.strip("%"))
        self.tys[name] = ty
        return self.env[name]

    def holds(self, claim) -> bool:
        self.sol.push()
        self.sol.add(z3.Not(claim))
        self.res = self.sol.check()
        self.sol.pop()
        return self.res == z3.unsat

    def guesses(self, name: str, older: set[str]) -> list[tuple]:
        """(name, what it stays below, strictly or not), of those not dropped."""
        ty = self.tys[name]
        if ty not in ("i32", "i64"):
            return []
        tops = dict.fromkeys(x for x, y in self.tops if x in older and (y not in older or y in self.guessed) and self.tys.get(x) == ty)
        if tops:
            self.guessed.add(name)
        return [g for t in tops for g in ((name, t, False), (name, t, True)) if g not in self.false]

    def claim(self, g: tuple, value):
        top = self.env[g[1]]
        return z3.ULT(value, top) if g[2] else z3.ULE(value, top)

    def settle(self, gs: list[tuple], value) -> None:
        for g in gs:
            if g not in self.false and not self.holds(self.claim(g, value)):
                self.false |= {g, (*g[:2], True)}  # not at most it, so not below it either

    def run(self) -> list[tuple[Node, str]]:
        """The checks of `gone` not shown, and why."""
        while True:
            before = len(self.false)
            self.sol, self.env, self.tys, self.left = z3.SolverFor("QF_BV"), {}, {}, []
            self.sol.set("timeout", self.ms)
            for name, ty, _ in self.fn.params:
                if ty != "st":
                    self.fresh(name, ty)
            self.walk(self.fn.body, [])
            if len(self.false) == before:
                return self.left

    def inside(self, nodes: list[Node], around: list, given=None) -> bool:
        """Walks a region; what is learned in it ends with it. Whether its end or an exit to just behind it is reached."""
        self.sol.push()
        if given is not None:
            self.sol.add(given)
        self.walk(nodes, around)
        self.sol.pop()
        return comes_back(nodes)

    def walk(self, nodes: list[Node], around: list) -> None:
        """`around`: for each region around, inner last, the guesses of each value its node gives."""
        env, sol = self.env, self.sol
        for nd in nodes:
            op, _, sub = nd.op.replace(".nt", "").partition(".")
            if op == "exit":
                if nd.exit_k < len(around):
                    for gs, a in zip(around[-1 - nd.exit_k][0], nd.args):
                        self.settle(gs, env.get(a))
                continue
            if op == "next":
                for gs, a in zip(around[-1][1], nd.args):
                    self.settle(gs, env.get(a))
                continue
            if op == "trapif":
                c = env[nd.args[0]] == 0
                if id(nd) in self.gone and not self.holds(c):
                    self.left.append((nd, "it may fire" if self.res == z3.sat else "no answer in time"))
                sol.add(c)
                continue
            if op == "fact":
                v = env[nd.args[0]]
                lo, hi = (bv_val(parse_int_lit(nd.attrs[k]), v.size()) for k in ("lo", "hi"))
                sol.add(z3.ULE(v - lo, hi - lo))
                continue
            if op == "readable":
                continue
            vals = [r for r in nd.results if r.ty != "st"]
            if op in ("if", "block", "loop", "switch"):
                older = {n for n in env}
                for r in vals:
                    self.tys[r.name] = r.ty
                gives = [self.guesses(r.name, older) if r.ty != "st" else [] for r in nd.results]
                if op == "if":
                    c = env[nd.args[0]] == 1
                    back = self.inside(nd.body, [*around, (gives, [])], c), self.inside(nd.else_body, [*around, (gives, [])], z3.Not(c))
                    if back != (True, True):
                        sol.add(c if back[0] else z3.Not(c) if back[1] else z3.BoolVal(False))
                elif op == "loop":
                    for n, t, _ in nd.params:
                        self.tys[n] = t
                    outside, self.tops = self.tops, self.within[id(nd)]
                    keeps = [self.guesses(n, older) if t != "st" else [] for n, t, _ in nd.params]
                    for gs, (_, _, init) in zip(keeps, nd.params):
                        self.settle(gs, env.get(init))
                    sol.push()
                    for gs, (n, t, _) in zip(keeps, nd.params):
                        if t != "st":
                            v = self.fresh(n, t)
                            sol.add(*(self.claim(g, v) for g in gs if g not in self.false))
                    self.walk(nd.body, [*around, (gives, keeps)])
                    sol.pop()
                    self.tops = outside
                else:
                    for inner in (nd.body, nd.default_body, *(c for _, c in nd.cases)):
                        self.inside(inner, [*around, (gives, [])])
                for n in [n for n in env if n not in older]:
                    del env[n]  # what was made inside is not seen from here
                for gs, r in zip(gives, nd.results):
                    if r.ty != "st":
                        v = self.fresh(r.name, r.ty)
                        sol.add(*(self.claim(g, v) for g in gs if g not in self.false))
                continue
            if id(nd) in self.gone:  # x rem.u n: a 0 for n would trap
                x, n = (env[a] for a in nd.args[:2])
                if not self.holds(z3.ULT(x, n) if self.gone[id(nd)] == "below" else z3.And(z3.ULE(x, n), z3.Or(n != 0, z3.BoolVal(nd.op.endswith(".nt"))))):
                    self.left.append((nd, "x may be larger" if self.res == z3.sat else "no answer in time"))
            for r in vals:
                self.tys[r.name] = r.ty
            if vals and vals[0].ty in TY_INT_BITS and all(x in env for x in nd.args if x.startswith("%")):
                if self.made(nd, op, sub, vals):
                    continue
            for r in vals:
                self.fresh(r.name, r.ty)

    def made(self, nd: Node, op: str, sub: str, vals: list[ValDecl]) -> bool:
        """Says what an operation gives, if it is one that is followed."""
        env, name, w = self.env, vals[0].name, self.bits(vals[0].ty)
        if op == "const":
            env[name] = bv_val(parse_int_lit(nd.args[0]), w)
            return True
        xs = [env[a] for a in nd.args if a.startswith("%")]
        bit = lambda c: z3.If(c, bv_val(1, 1), bv_val(0, 1))
        if op == "icmp":
            env[name] = bit(eval_icmp(sub, *xs))
        elif op in ("add", "sub", "and", "or", "xor"):
            x, y = xs
            env[name] = x + y if op == "add" else x - y if op == "sub" else x & y if op == "and" else x | y if op == "or" else x ^ y
        elif op in ("addo", "subo"):
            x, y = xs
            ext = z3.SignExt if sub == "s" else z3.ZeroExt
            wide = ext(1, x) + ext(1, y) if op == "addo" else ext(1, x) - ext(1, y)
            env[name] = x + y if op == "addo" else x - y
            env[vals[1].name] = bit(wide != ext(1, env[name]))
        elif op == "mulo" and sub == "u":
            x, y = xs
            self.fresh(name, vals[0].ty)
            k = next((v for v in map(z3.simplify, (y, x)) if z3.is_bv_value(v) and v.as_long() > 0), None)
            if k is not None:  # x * k is past the end where x is above the end divided by k
                env[vals[1].name] = bit(z3.UGT(x if k.eq(z3.simplify(y)) else y, bv_val(((1 << w) - 1) // k.as_long(), w)))
            else:
                self.fresh(vals[1].name, "i1")
                for a in range(4, w, 4):  # both below powers of two that make no more than the end
                    self.sol.add(z3.Implies(z3.And(z3.ULE(x, bv_val(1 << a, w)), z3.ULT(y, bv_val(1 << (w - a), w))), env[vals[1].name] == 0))
        elif op in ("div", "rem") and sub == "u":
            x, y = xs
            v = self.fresh(name, vals[0].ty)
            self.sol.add(y != 0, z3.ULE(v, x))  # a zero traps, or is ruled out by who wrote .nt
            if op == "rem":
                self.sol.add(z3.ULT(v, y))
        elif op in ("shl", "shr") and z3.is_bv_value(z3.simplify(xs[1])):
            env[name] = xs[0] << xs[1] if op == "shl" else xs[0] >> xs[1] if sub == "s" else z3.LShR(xs[0], xs[1])
            if z3.simplify(xs[1]).as_long() >= w:
                self.fresh(name, vals[0].ty)
        elif op == "select":
            env[name] = z3.If(xs[0] == 1, xs[1], xs[2])
        elif op == "zext":
            env[name] = z3.ZeroExt(w - xs[0].size(), xs[0])
        elif op == "sext":
            env[name] = z3.SignExt(w - xs[0].size(), xs[0])
        elif op == "trunc":
            env[name] = z3.Extract(w - 1, 0, xs[0])
        else:
            return False
        return True


def comes_back(nodes: list[Node], depth: int = 0) -> bool:
    """Whether control can go on behind the node that holds these, `depth` nodes up."""
    return any((nd.op == "exit" and nd.exit_k == depth)
               or any(comes_back(inner, depth + 1) for inner in (nd.body, nd.else_body, nd.default_body, *(c for _, c in nd.cases)))
               for nd in nodes)


def check_gone(before: Module, after: Module, timeout_ms: int) -> tuple[bool, str]:
    """AFTER is BEFORE without some checks, and each of them is shown never to fire."""
    msgs, total = [], 0
    for name, bf in before.funcs.items():
        if name not in after.funcs:
            msgs.append(f"{name}: missing in AFTER")
            continue
        gone: dict[int, str] = {}
        why = without_checks(bf.body, after.funcs[name].body, {p: q for (p, _, _), (q, _, _) in zip(after.funcs[name].params, bf.params)}, gone)
        if why:
            msgs.append(f"{name}: {why}")
        elif gone:
            total += len(gone)
            msgs += [f"{name}: not shown, {why}: {nd.raw_line.strip()}" for nd, why in CannotFire(before, bf, gone, timeout_ms).run()]
    return (False, "check-gone: FAIL\n  " + "\n  ".join(msgs)) if msgs else (True, f"check-gone: ok ({total} checks cannot fire or remainders are plain)")


# ---------------------------------------------------------------------------
# Z3 SMT translation validator
# ---------------------------------------------------------------------------

def require_z3(flag: bool) -> bool:
    if z3 is not None:
        return True
    if flag:
        print("gir_tv: z3 Python bindings not installed (--require-z3)", file=sys.stderr)
        sys.exit(2)
    print("gir_tv: skipped (no z3)")
    return False


def bv_val(v: int, bits: int):
    return z3.BitVecVal(v & ((1 << bits) - 1), bits)


def z3_clz(x, bits: int):
    res = bv_val(bits, bits)
    for i in range(bits):
        bit = z3.Extract(i, i, x)
        res = z3.If(bit == 1, bv_val(bits - 1 - i, bits), res)
    return res


def z3_ctz(x, bits: int):
    res = bv_val(bits, bits)
    for i in range(bits - 1, -1, -1):
        bit = z3.Extract(i, i, x)
        res = z3.If(bit == 1, bv_val(i, bits), res)
    return res


def z3_popcnt(x, bits: int):
    acc = bv_val(0, bits)
    for i in range(bits):
        acc = acc + z3.ZeroExt(bits - 1, z3.Extract(i, i, x))
    return acc


def z3_bswap(x, bits: int):
    if bits <= 8:
        return x
    nbytes = bits // 8
    parts = [z3.Extract(8 * (i + 1) - 1, 8 * i, x) for i in range(nbytes)]
    return z3.Concat(*parts)


# Memory is a set of objects, as in lowend run (src/g_run.h): a pointer belongs to the object it was made from, and
# an access lies inside that object, aligned as it says. So every memory is looked at one object at a time: a slot,
# named by its address, or OUT, all that is no slot of the function at hand. Pointers whose object is not known here
# (loaded, chosen, given by unknown code) have the root None and are asked which object they are in. Of BEFORE all
# this is assumed, for a program that breaks it has no meaning to keep; of AFTER it is to be proved (`bound`).
OUT = -1
SLOTS: dict[int, int] = {}  # address -> size, of the slots of both programs
WRITES: dict[int, tuple] = {}  # what a memory made here is: (itself, the one before, what was done, ...)
LOADS: dict[tuple, tuple] = {}


def made(mem, *how):
    m = z3.FreshConst(mem.sort(), "mem")
    WRITES[m.get_id()] = m, mem, *how
    return m


def z3_store(mem, addr, val, nbytes: int, root: int | None = OUT, align: int = 1):
    if val.size() < 8 * nbytes:
        val = z3.ZeroExt(8 * nbytes - val.size(), val)
    return made(mem, "store", addr, nbytes, val, root, align)


def z3_fill_mem(mem, addr, byte_val, size: int, root: int | None = OUT):
    return made(mem, "fill", addr, size, byte_val, root, 1)


def z3_copy_mem(mem, dst, src, size: int, root: int | None = OUT, src_root: int | None = OUT):
    return made(mem, "copy", dst, size, src, root, src_root)


def apart(addr, to) -> int | None:
    """addr - to, where that is the same number for every input."""
    if z3.eq(addr, to):
        return 0
    d = const_of(z3.simplify(addr - to))
    return d if d is None or d < 1 << (addr.size() - 1) else d - (1 << addr.size())


def low_bits(v, shift, bits: int):
    """The bits of v from 8*shift up; shift is an address term or a number."""
    if isinstance(shift, int):
        return z3.Extract(8 * shift + bits - 1, 8 * shift, v)
    by = z3.ZeroExt(v.size() - shift.size(), shift) if v.size() > shift.size() else z3.Extract(v.size() - 1, 0, shift)
    return z3.Extract(bits - 1, 0, z3.LShR(v, 8 * by))


def z3_load(mem, addr, nbytes: int, root: int | None = OUT, align: int = 1):
    """The bytes at addr, which lie in the object root, as one value."""
    at = const_of(addr)
    if at is not None:
        align = at & -at if at else 1 << 20
    if root is None:
        if at is not None:
            return z3_load(mem, addr, nbytes, next((o for o, n in SLOTS.items() if o <= at < o + n), OUT), align)
        out = z3_load(mem, addr, nbytes, OUT, align)
        for o, n in SLOTS.items():
            out = z3.If(z3.ULT(addr - o, bv_val(n, addr.size())), z3_load(mem, addr, nbytes, o, align), out)
        return out
    key = mem.get_id(), addr.get_id(), nbytes, root, align
    if key not in LOADS:
        LOADS[key] = z3_look(mem, addr, nbytes, root, align), mem, addr  # these two too, so that the numbers stay theirs
    return LOADS[key][0]


def z3_look(mem, addr, nb: int, root: int, align: int):
    while True:
        if z3.is_app_of(mem, z3.Z3_OP_ITE):
            c, a, b = mem.children()
            x, y = z3_load(a, addr, nb, root, align), z3_load(b, addr, nb, root, align)
            return x if z3.eq(x, y) else z3.If(c, x, y)
        w = WRITES.get(mem.get_id())
        if w is None:
            return base_load(str(mem), addr, nb, root, align)
        _, before, how, *more = w
        if how == "code":  # what is not known here may change all but the slots it was never shown
            name, shown = more
            if root == OUT or root in shown:
                return base_load(name, addr, nb, root, align)
            mem = before
            continue
        to, n, val, to_root, to_align = more
        d = apart(addr, to)
        if (to_root is not None and to_root != root) or (d is not None and (d <= -nb or d >= n)):
            mem = before
            continue
        break
    whole = how == "fill" and root != OUT and const_of(to) == root and n == SLOTS[root]
    if how == "fill" and (whole or (d is not None and 0 <= d <= n - nb)):
        return val if nb == 1 else z3.Concat(*[val] * nb)
    if how == "store" and d is not None and 0 <= d <= n - nb:
        return val if n == nb else low_bits(val, d, 8 * nb)
    rest = lambda: z3_load(before, addr, nb, root, align)
    if how == "store" and align >= nb and to_align >= n:  # two aligned accesses lie apart, or one in the other
        if nb == n:
            return z3.If(addr == to, val, rest())
        if nb < n:
            return z3.If(addr & ~bv_val(n - 1, addr.size()) == to, low_bits(val, addr & (n - 1), 8 * nb), rest())
        by = to & (nb - 1)
        by = 8 * (z3.ZeroExt(8 * nb - by.size(), by) if 8 * nb > by.size() else z3.Extract(8 * nb - 1, 0, by))
        part, ones = z3.ZeroExt(8 * (nb - n), val) << by, bv_val((1 << 8 * n) - 1, 8 * nb) << by
        return z3.If(to & ~bv_val(nb - 1, addr.size()) == addr, (rest() & ~ones) | part, rest())
    if nb > 1:
        return z3.Concat(*(z3_load(mem, addr + k, 1, root, 1) for k in reversed(range(nb))))
    inside = z3.ULT(addr - to, bv_val(n, addr.size()))
    if how == "store":
        return z3.If(inside, low_bits(val, addr - to, 8) if n > 1 else val, rest())
    if how == "fill":
        return z3.If(inside, val, rest())
    return z3.If(inside, z3_load(before, val + (addr - to), 1, to_align, 1), rest())  # copy: its last is the source's root


def pieces_of(name: str, root: int) -> list:
    """A small slot in a memory of any content: one name for each eight bytes, or each byte."""
    step = 8 if SLOTS[root] % 8 == 0 else 1
    return [z3.BitVec(f"{name}_{root + o:x}", 8 * step) for o in range(0, SLOTS[root], step)]


def base_load(name: str, addr, nb: int, root: int, align: int):
    """The same from the memory of that name, of which nothing is known: an array of eight bytes at each multiple of 8."""
    pb = addr.size()
    if root != OUT and 0 < SLOTS[root] <= 64:
        ps, d = pieces_of(name, root), apart(addr, bv_val(root, pb))
        step = ps[0].size() // 8
        if d is None and nb == step and align >= nb:
            out = ps[-1]
            for k in reversed(range(len(ps) - 1)):
                out = z3.If(addr == root + k * step, ps[k], out)
            return out
        if d is not None and nb == step and d % step == 0 and 0 <= d < SLOTS[root]:
            return ps[d // step]
        full = z3.Concat(*reversed(ps)) if len(ps) > 1 else ps[0]
        if d is None:
            return low_bits(z3.ZeroExt(8 * nb, full), addr - root, 8 * nb)
        return low_bits(full, d, 8 * nb) if 0 <= d <= SLOTS[root] - nb else bv_val(0, 8 * nb)  # outside: `bound` fails
    words = z3.Array(name if root == OUT else f"{name}@{root:x}", z3.BitVecSort(pb), z3.BitVecSort(64))
    if nb % 8 == 0 and align >= 8:
        ws = [z3.Select(words, addr + 8 * k if k else addr) for k in range(nb // 8)]
        return ws[0] if len(ws) == 1 else z3.Concat(*reversed(ws))
    if nb < 8 and align >= nb:
        return low_bits(z3.Select(words, addr & ~bv_val(7, pb)), addr & 7, 8 * nb)
    return z3.Concat(*(base_load(name, addr + k, 1, root, 1) for k in reversed(range(nb))))


def bound(mod: "Module", act, addr, nb: int, root: int | None, align: int = 1) -> None:
    """An access of nb bytes when act: inside its object and aligned."""
    pb = addr.size()
    lo, hi, _ = region_of(pb)

    def inside(o: int):
        if o == OUT:
            return z3.Or(z3.ULE(addr, bv_val(lo - nb, pb)), z3.UGE(addr, bv_val(hi, pb)))
        return z3.ULE(addr - o, bv_val(SLOTS[o] - nb, pb)) if SLOTS[o] >= nb else z3.BoolVal(False)

    ok = inside(root) if root is not None else z3.Or(inside(OUT), *(inside(o) for o in SLOTS))
    if align > 1:
        ok = z3.And(ok, z3.Extract(align.bit_length() - 2, 0, addr) == 0)
    if not z3.is_true(z3.simplify(ok)):
        mod.bounds.append((len(mod.trace), z3.Implies(act, ok)))


def region_of(pb: int) -> tuple[int, int, int]:
    """Where slots are: from, to, and from where those only AFTER has."""
    return (0x4000_0000_0000_0000, 0x4000_0000_3000_0000, 0x4000_0000_2000_0000) if pb == 64 else (0x4000_0000, 0x5000_0000, 0x4800_0000)


@dataclass
class ExecState:
    env: dict[str, object]
    tys: dict[str, str]
    mem: object
    trapped: object
    trap_code: object
    returned: object
    ret_vals: list[object]
    exited: object
    exits: dict[int, tuple]  # by how many regions are still to be left: when, and the values carried
    nexted: object
    next_vals: list[object]

    def clone(self) -> "ExecState":
        return ExecState(
            dict(self.env),
            dict(self.tys),
            self.mem,
            self.trapped,
            self.trap_code,
            self.returned,
            list(self.ret_vals),
            self.exited,
            dict(self.exits),
            self.nexted,
            list(self.next_vals),
        )


def active_cond(st: ExecState):
    return z3.And(z3.Not(st.trapped), z3.Not(st.returned), z3.Not(st.exited), z3.Not(st.nexted))


def never(act) -> bool:
    """Is there no input for which act holds?"""
    s = z3.Solver()
    s.set("timeout", 1000)
    s.add(act)
    return s.check() == z3.unsat


def facts_of(act) -> list[tuple]:
    """What is so wherever `act` is: (a condition met in it, true or false)."""
    out, todo = {}, [(z3.simplify(act), True)]
    while todo:
        f, yes = todo.pop()
        if z3.is_not(f):
            todo.append((f.arg(0), not yes))
        elif (z3.is_and(f) and yes) or (z3.is_or(f) and not yes):
            todo += [(g, yes) for g in f.children()]
        elif not z3.is_true(f) and not z3.is_false(f):
            out[f.get_id()] = f, z3.BoolVal(yes)
    return list(out.values())


def where(act, v):
    """v, which nothing asks for but where `act` is, without the conditions that are settled there."""
    known = facts_of(act)
    for _ in range(3):
        w = z3.simplify(z3.substitute(z3.simplify(v), *known))
        if z3.eq(v, w):
            break
        v = w
    return v


def ty_bits(ty: str, ptr_bits: int) -> int:
    if ty == "ptr":
        return ptr_bits
    if ty == "f32":
        return 32
    if ty == "f64":
        return 64
    if ty in TY_INT_BITS:
        return TY_INT_BITS[ty]
    if ty in LANES:
        return 128
    raise ValueError(f"unsupported type {ty!r}")


def ty_bytes(ty: str, ptr_bits: int) -> int:
    return max(1, (ty_bits(ty, ptr_bits) + 7) // 8)


def merge_expr(cond, a, b):
    if a is b:
        return a
    if isinstance(a, bool) and isinstance(b, bool):
        return z3.If(cond, z3.BoolVal(a), z3.BoolVal(b))
    return z3.If(cond, a, b)


def merge_lists(cond, la: list, lb: list) -> list:
    n = max(len(la), len(lb))
    out = []
    for k in range(n):
        va = la[k] if k < len(la) else bv_val(0, 64)
        vb = lb[k] if k < len(lb) else bv_val(0, 64)
        if va.sort() != vb.sort():
            # pad mismatched sorts defensively
            out.append(va)
        else:
            out.append(z3.If(cond, va, vb))
    return out


def add_exit(st: ExecState, level: int, when, vals: list) -> None:
    if level in st.exits:
        before, old = st.exits[level]
        st.exits[level] = z3.Or(before, when), merge_lists(when, vals, old)
    else:
        st.exits[level] = when, vals


def give_back(mod: "Module", st: ExecState, act, vals: list, up: int | None) -> None:
    """A return; see `up` of exec_nodes."""
    if up is None:
        mod.returns += 1
        st.ret_vals = merge_lists(act, vals, st.ret_vals)
        st.returned = z3.Or(st.returned, act)
    else:
        add_exit(st, up, act, vals)
        st.exited = z3.Or(st.exited, act)


def end_region(st: ExecState, nd: Node, inside: list[ExecState], act) -> None:
    """After a block, or the arms of an `if`: what left just it gives its results, what leaves more goes on out."""
    gone = ExecState({}, {}, None, None, None, None, [], None, {}, None, [])
    for one in inside:
        for level, (when, vals) in one.exits.items():
            add_exit(gone, level, when, vals)
    _, vals = gone.exits.pop(0, (None, []))
    for r, v in zip([r for r in nd.results if r.ty != "st"], vals):
        st.env[r.name], st.tys[r.name] = v, r.ty
    for level, (when, vals) in gone.exits.items():
        add_exit(st, level - 1, z3.And(act, when), vals)
        st.exited = z3.Or(st.exited, z3.And(act, when))


def merge_states(cond, a: ExecState, b: ExecState) -> ExecState:
    env = dict(a.env)
    tys = dict(a.tys)
    for k, vb in b.env.items():
        if k in a.env and a.env[k].sort() == vb.sort():
            env[k] = z3.If(cond, a.env[k], vb)
        elif k not in env:
            env[k] = vb
            tys[k] = b.tys[k]
    return ExecState(
        env=env,
        tys=tys,
        mem=z3.If(cond, a.mem, b.mem),
        trapped=z3.If(cond, a.trapped, b.trapped),
        trap_code=z3.If(cond, a.trap_code, b.trap_code),
        returned=z3.If(cond, a.returned, b.returned),
        ret_vals=merge_lists(cond, a.ret_vals, b.ret_vals),
        exited=z3.BoolVal(False),
        exits={},
        nexted=z3.If(cond, a.nexted, b.nexted),
        next_vals=merge_lists(cond, a.next_vals, b.next_vals),
    )


def float_bits(tok: str, bits: int) -> int:
    """The bits of a float literal as .gir writes them (every one is exact in its type)."""
    m = re.fullmatch(r"(-?)nan(?::(0x[0-9a-fA-F]+))?", tok)
    if m:
        frac, top = (52, 0x7FF) if bits == 64 else (23, 0xFF)
        return (int(m[1] == "-") << (bits - 1)) | (top << frac) | (int(m[2], 16) if m[2] else 1 << (frac - 1))
    v = float(tok) if tok.lstrip("-") == "inf" else float.fromhex(tok)
    return int.from_bytes(struct.pack(">d" if bits == 64 else ">f", v), "big")


def unknown_fn(name: str, args: list, out):
    """What a float operation gives: some function of the bits it is given, the same in both programs. No pass
    rewrites floats, so nothing more has to be known of them; a rewrite that needed more would be refused."""
    return z3.Function(name + "".join(f"_{a.size()}" for a in args), *[a.sort() for a in args], out)(*args)


BLURS: dict[int, tuple] = {}


def blurred(f):
    """f with its products and divisions, but for multiples by a number of one or two bits, made unknown functions
    of what they are given. What holds for any such function holds for these; what does not may still hold."""
    todo = [f]
    while todo:
        g = todo[-1]
        if g.get_id() in BLURS:
            todo.pop()
            continue
        if not z3.is_app(g) or g.num_args() == 0:
            BLURS[g.get_id()] = g, g
            continue
        kids = g.children()
        wait = [k for k in kids if k.get_id() not in BLURS]
        if wait:
            todo += wait
            continue
        new, kind = [BLURS[k.get_id()][1] for k in kids], g.decl().kind()
        hard = kind in DIV_KINDS
        if kind == z3.Z3_OP_BMUL:
            few = [k for k in new if z3.is_bv_value(k) and min(k.as_long().bit_count(), (-k.as_long() % (1 << k.size())).bit_count()) <= 2]
            hard = len(new) - len(few) > 1 or not few
            new.sort(key=lambda k: k.get_id())  # in either order the same
        out = unknown_fn(f"blur_{kind}_{len(new)}", new, g.sort()) if hard else g.decl()(*new) if any(not z3.eq(a, b) for a, b in zip(kids, new)) else g
        BLURS[g.get_id()] = g, out
    return BLURS[f.get_id()][1]


DIV_KINDS = {} if z3 is None else {  # (signed, remainder)
    z3.Z3_OP_BSDIV: (True, False), z3.Z3_OP_BSDIV_I: (True, False), z3.Z3_OP_BUDIV: (False, False), z3.Z3_OP_BUDIV_I: (False, False),
    z3.Z3_OP_BSREM: (True, True), z3.Z3_OP_BSREM_I: (True, True), z3.Z3_OP_BUREM: (False, True), z3.Z3_OP_BUREM_I: (False, True)}


def divided_by_known(mod: "Module", f, seen: dict):
    """f with each division whose divisor has turned out a constant written as eval_div writes one."""
    todo = [f]
    while todo:
        g = todo[-1]
        if g.get_id() in seen:
            todo.pop()
            continue
        wait = [k for k in g.children() if k.get_id() not in seen]
        if wait:
            todo += wait
            continue
        kids = g.children()
        new = [seen[k.get_id()][1] for k in kids]
        out = g.decl()(*new) if any(not z3.eq(a, b) for a, b in zip(kids, new)) else g
        how = DIV_KINDS.get(g.decl().kind()) if len(new) == 2 else None
        if how and z3.is_bv_value(new[1]) and new[1].as_long():
            out = eval_div(mod, how[0], new[0], new[1], how[1])
        seen[g.get_id()] = g, out
    return seen[f.get_id()][1]


def const_of(x) -> int | None:
    x = z3.simplify(x)
    return x.as_long() if z3.is_bv_value(x) else None


def mul_high(signed: bool, a, b):
    ext = z3.SignExt if signed else z3.ZeroExt
    w = a.size()
    return z3.Extract(2 * w - 1, w, ext(w, a) * ext(w, b))


def eval_mulhi(mod: "Module", signed: bool, a, b):
    ca, cb, w = const_of(a), const_of(b), a.size()
    if ca is not None and cb is None:
        a, b, ca, cb = b, a, cb, ca
    if ca is not None or cb is None or cb & (cb - 1) == 0:
        return mul_high(signed, a, b)
    v = unknown_fn(f"mulhi_{'s' if signed else 'u'}", [a, bv_val(cb, w)], a.sort())
    mod.highs.append((signed, a, cb, v))
    return v


def div_pow2(signed: bool, a, k: int):
    """a / 2^k: a shift, of a negative a moved up by 2^k - 1 (proved against division in check-rules)."""
    w = a.size()
    if k == 0:
        return a
    if not signed:
        return z3.LShR(a, bv_val(k, w))
    return (a + z3.LShR(a >> bv_val(w - 1, w), bv_val(w - k, w))) >> bv_val(k, w)


def rem_pow2(signed: bool, a, k: int):
    """a % 2^k, as a less the multiple of 2^k it is moved to (proved likewise)."""
    w = a.size()
    if k == 0:
        return bv_val(0, w)
    if not signed:
        return a & bv_val((1 << k) - 1, w)
    return a - ((a + z3.LShR(a >> bv_val(w - 1, w), bv_val(w - k, w))) & bv_val(-(1 << k), w))


def eval_div(mod: "Module", signed: bool, a, b, rem: bool):
    """a / b or its remainder, where it does not trap. A division by a constant that is no power of 2 stays an
    unknown of a and the constant: solvers do not get through one at 64 bits. division_lemmas() says what it is."""
    w, d = a.size(), const_of(b)
    if d is None or d == 0 or const_of(a) is not None or w == 1:
        safe = z3.If(b == 0, bv_val(1, w), b)
        if rem:
            return z3.SRem(a, safe) if signed else z3.URem(a, safe)
        return a / safe if signed else z3.UDiv(a, safe)
    neg = signed and d >> (w - 1) == 1
    mag = (1 << w) - d if neg else d
    if mag & (mag - 1) == 0:
        if rem:
            return rem_pow2(signed, a, mag.bit_length() - 1)
        q = div_pow2(signed, a, mag.bit_length() - 1)
    elif not signed and mag >> (w - 1):
        q = z3.If(z3.UGE(a, b), bv_val(1, w), bv_val(0, w))
    else:
        q = unknown_fn(f"div_{'s' if signed else 'u'}", [a, bv_val(mag, w)], a.sort())
        mod.quots.append((signed, a, mag, q))
    if rem:  # its sign is the dividend's: the divisor's changes nothing
        return a - q * bv_val(mag, w)
    return -q if neg else q


def quot_by_high(signed: bool, a, d: int, m: int, h, w: int):
    """a / d written with h, the high half of a*m, when m is close enough to a power of 2 over d; else None.
    Unsigned: with e = m*d - 2^(w+k) and 0 <= e <= 2^k, a*m / 2^(w+k) lies less than 1/d above a/d for every
    a < 2^w, and a/d is at least 1/d below the next whole number. The same with m + 2^w, by an addition of a.
    Signed, 0 < e < 2^(k+1): the same for a >= 0, and one too little for a < 0. The numbers are checked here,
    exactly; where they come from does not matter."""
    if signed:
        for k in range(w - 1):
            if 0 < m * d - (1 << (w + k)) < 2 << k:
                top = h + a if m >> (w - 1) else h
                return (top >> bv_val(k, w)) + z3.LShR(a, bv_val(w - 1, w))
        return None
    for k in range(w):
        if 0 <= m * d - (1 << (w + k)) <= 1 << k:
            return z3.LShR(h, bv_val(k, w))
    for k in range(1, w):
        if 0 <= (m + (1 << w)) * d - (1 << (w + k)) <= 1 << k:
            return z3.LShR(z3.LShR(a - h, bv_val(1, w)) + h, bv_val(k - 1, w))
    return None


def division_forms(mods: list["Module"]) -> list[tuple]:
    """(when, q, form): q, a division left as an unknown, is form where `when` holds."""
    out = []
    for sq, a, d, q in [x for m in mods for x in m.quots]:
        for sh, b, k, h in [x for m in mods for x in m.highs]:
            if sq == sh and a.size() == b.size():
                form = quot_by_high(sq, b, d, k, h, a.size())
                if form is not None:
                    out.append((a == b, q, form))
    return out


def eval_icmp(pred: str, a, b):
    if pred == "eq":
        return a == b
    if pred == "ne":
        return a != b
    if pred == "slt":
        return a < b
    if pred == "sle":
        return a <= b
    if pred == "sgt":
        return a > b
    if pred == "sge":
        return a >= b
    if pred == "ult":
        return z3.ULT(a, b)
    if pred == "ule":
        return z3.ULE(a, b)
    if pred == "ugt":
        return z3.UGT(a, b)
    if pred == "uge":
        return z3.UGE(a, b)
    raise ValueError(f"unknown icmp predicate {pred!r}")


def lanes_of(x, w: int) -> list:
    """The lanes of a 128-bit value, lane 0 (the lowest bits) first."""
    return [z3.Extract(k + w - 1, k, x) for k in range(0, 128, w)]


def of_lanes(vals: list):
    return z3.Concat(*reversed(vals))


def exec_lanes(st: ExecState, nd: Node, op: str, sub: str, base_op: str) -> bool:
    """An operation on lanes, each lane by itself; False when nd is not one. A float operation is the same unknown
    function in every lane as it is of one float."""
    if op not in ("add", "sub", "mul", "fadd", "fsub", "fmul", "fdiv", "fmin", "fmax", "fsqrt", "fneg", "fabs",
                  "vicmp", "vfcmp", "vsel", "splat", "extract", "insert", "shuffle"):
        return False  # and or xor are the same on lanes as on the whole
    res = nd.results[0]
    ty = res.ty if op == "splat" else st.tys[nd.args[0]]
    if ty not in LANES:
        return False
    w = LANES[ty]
    given = [st.env[a] for a in nd.args]
    k = parse_int_lit(nd.attrs.get("lane", "0"))
    if op == "vsel":
        m, a, b = given
        r = (m & a) | (~m & b)
    elif op == "splat":
        r = of_lanes([given[0]] * (128 // w))
    elif op == "extract":
        r = lanes_of(given[0], w)[k]
    elif op == "insert":
        parts = lanes_of(given[0], w)
        parts[k] = given[1]
        r = of_lanes(parts)
    elif op == "shuffle":
        parts, out = lanes_of(given[0], 8), []
        for i in lanes_of(given[1], 8):
            v = bv_val(0, 8)
            for j, p in enumerate(parts):
                v = z3.If(i == j, p, v)
            out.append(v)
        r = of_lanes(out)
    else:
        sign, out = bv_val(1 << (w - 1), w), []
        for q in zip(*[lanes_of(x, w) for x in given]):
            if op in ("add", "sub", "mul"):
                out.append(q[0] + q[1] if op == "add" else q[0] - q[1] if op == "sub" else q[0] * q[1])
            elif op in ("fneg", "fabs"):
                out.append(q[0] ^ sign if op == "fneg" else q[0] & ~sign)
            elif op == "vicmp":
                out.append(z3.If(eval_icmp(sub, *q), bv_val(-1, w), bv_val(0, w)))
            elif op == "vfcmp":
                out.append(z3.SignExt(w - 1, unknown_fn(f"fcmp.{sub}_to1", list(q), z3.BitVecSort(1))))
            else:
                out.append(unknown_fn(f"{base_op}_to{w}", list(q), z3.BitVecSort(w)))
        r = of_lanes(out)
    st.env[res.name], st.tys[res.name] = r, res.ty
    return True


def shift_amt(b, bits: int):
    return b & bv_val(bits - 1, bits)


def root_of(st: ExecState, name: str) -> int | None:
    """The object a pointer belongs to, where that is known: kept beside the types, under ("root", name)."""
    return st.tys.get(("root", name))


def show_slots(mod: "Module", st: ExecState, nd: Node, op: str, followed: bool) -> None:
    """Notes the slots whose address this node takes to where it is not followed."""
    if op in ("load", "ptradd", "icmp") or followed:
        return
    if op in ("memcpy", "memset") and const_of(st.env[nd.args[2]]) is not None:
        return
    names = nd.args[1:2] if op == "store" else [*nd.args, *(iv for _, _, iv in nd.params), nd.sym]
    mod.shown |= {r for n in names if (r := root_of(st, n)) is not None and r != OUT}


def note_access(mod: "Module | None", nd: Node, act, addr, nb: int, ptr_bits: int, writes: bool) -> None:
    """A load or store with a class: the module promises its bytes are not those of an access under a
    disjoint class, unless neither writes. Where that is false the input has no meaning to keep."""
    c = parse_int_lit(nd.attrs.get("class", "0"))
    if mod is None or c == 0:
        return
    for when, addr2, nb2, c2, w2 in mod.touched:
        if (c, c2) in mod.disjoint and (writes or w2):
            # byte i here is not byte j there, one inequality for each i and j: what the array theory asks for
            apart = [addr + bv_val(i, ptr_bits) != addr2 + bv_val(j, ptr_bits) for i in range(nb) for j in range(nb2)]
            mod.claims.append(z3.Implies(z3.And(when, act), z3.And(*apart)))
    mod.touched.append((act, addr, nb, c, writes))


def note_event(mod: "Module", event: Event) -> int:
    mod.trace.append(("event", len(mod.events)))
    mod.events.append(event)
    return len(mod.events) - 1


def frees(mod: "Module", nd: Node, stack: tuple[str, ...] = ()) -> bool:
    """Whether this node, or one inside it, may come to run C code, which may take memory away."""
    if nd.op in ("call", "tailcall") and nd.sym in mod.funcs:
        return nd.sym not in stack and any(frees(mod, n, (*stack, nd.sym)) for n in mod.funcs[nd.sym].body)
    if nd.op.partition(".")[0] in ("call", "tailcall", "calli", "newctx", "swapctx"):
        return True
    return any(frees(mod, n, stack) for b in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)) for n in b)


def said_readable(p, n, root: int | None):
    """What `readable p, n` says of the numbers: the bytes do not go round the end and lie in one object."""
    pb = p.size()
    lo, hi, _ = region_of(pb)
    last = p + n - 1

    def inside(o: int):
        if o == OUT:
            return z3.Or(z3.ULT(last, bv_val(lo, pb)), z3.UGE(p, bv_val(hi, pb)))
        return z3.And(z3.ULE(p - o, bv_val(SLOTS[o], pb)), z3.ULE(n, bv_val(SLOTS[o], pb) - (p - o)))
    where_ = inside(root) if root is not None else z3.Or(inside(OUT), *(inside(o) for o in SLOTS))
    return z3.Implies(n != 0, z3.And(z3.ULE(p, last), where_))


def within(addr, nb: int, p, n):
    return z3.And(z3.UGE(n, nb), z3.ULE(addr - p, n - nb))


def may_read(b_mod: "Module", a_mod: "Module") -> list[tuple]:
    """(place in trace, claim) for each load of AFTER, and each `readable` there: BEFORE touches each of its bytes, or
    states them readable, with no call between that may take them away; and it states what AFTER states."""
    out = []
    say = z3.simplify
    was = [(span, say(act), say(addr), nb) for _, span, act, addr, nb, _, _ in b_mod.ranges]
    said = [(span, say(act), say(p), say(n)) for span, act, p, n in b_mod.readable]
    for at, span, act, addr, nb, is_load, root in a_mod.ranges:
        if not is_load or root not in (OUT, None):
            continue
        act, addr = say(act), say(addr)
        here = [w for w in was if w[0] == span]
        if any(z3.eq(addr, a) and nb <= n and z3.eq(act, w) for _, w, a, n in here):
            continue
        far = [(w, a, n, const_of(say(addr - a))) for _, w, a, n in here]
        pb = addr.size()
        near = [f for f in far if f[3] is not None and ((f[3] + nb - 1) % (1 << pb) < f[2] + nb - 1)]
        if not near:
            near = [f for f in far if f[3] is None]
        each = z3.And(*(z3.Or(*(z3.And(w, z3.ULT(addr + k - a, bv_val(n, pb))) for w, a, n, _ in near)) for k in range(nb)))
        out.append((at, z3.Implies(act, z3.Or(each, *(z3.And(w, within(addr, nb, p, n)) for sp, w, p, n in said if sp == span)))))
    for span, act, p, n in a_mod.readable:
        act, p, n = say(act), say(p), say(n)
        if not any(sp == span and z3.eq(w, act) and z3.eq(q, p) and z3.eq(k, n) for sp, w, q, k in said):
            out.append((0, z3.Implies(act, z3.Or(*(z3.And(w, q == p, k == n) for sp, w, q, k in said if sp == span)))))
    return out


def unknown_code(mod: "Module", st: ExecState, act, parts: list) -> int:
    """Something whose doing is not known here: an event that sees memory and may change all of it. The k-th ones of
    two programs share a name for what they leave, which is right once they are the same event on the same memory."""
    k = note_event(mod, Event(act, parts, st.mem))
    st.mem = z3.If(act, made(st.mem, "code", f"mem_after{k}", mod.shown), st.mem)
    return k


def lead(fn: Func) -> Func | None:
    """What stands for a call of fn that begins with a question one answer to which ends it: all it does up to there
    and the way out, and on the other way the call itself. That is the same as the call where what comes before the
    question only computes, reads and checks: done twice in a row it gives the same. None for any other function."""
    before = {"const", "symaddr", "add", "sub", "mul", "and", "or", "xor", "shl", "shr", "ptradd", "icmp", "select", "zext", "sext",
              "trunc", "bitcast", "addo", "subo", "mulo", "fact", "readable", "trapif", "load"}
    at = next((k for k, nd in enumerate(fn.body) if nd.op == "if"), None)
    if at is None or any(nd.op.partition(".")[0] not in before or "volatile" in nd.flags for nd in fn.body[:at]):
        return None
    q, rest = fn.body[at], fn.body[at + 1:]

    def ends(arm: list[Node]) -> bool:
        if any(nd.op.partition(".")[0] not in before for nd in arm[:-1]):
            return False
        return arm[-1].op == "return" or (arm[-1].op == "exit" and arm[-1].exit_k == 0 and len(rest) == 1 and rest[0].op == "return")

    way = [ends(q.body), ends(q.else_body)]
    if not any(way):
        return None
    gives = [ValDecl(("$" if t == "st" else "%") + f"lead{k}", t) for k, t in enumerate(fn.ret_tys)]
    passed = " ".join("," for _ in fn.params[1:])
    call = [Node(gives, "call", [p for p, _, _ in fn.params], {"passed": passed}, {"itself"}, sym=fn.name),
            Node([], "return", [g.name for g in gives], {}, set())]
    arms = (q.body, call) if way[0] else (call, q.else_body)
    after = [] if (q.body if way[0] else q.else_body)[-1].op == "return" else rest
    return Func(fn.name, fn.params, fn.ret_tys, fn.attrs, [*fn.body[:at], dataclasses.replace(q, body=arms[0], else_body=arms[1]), *after])


def asked_first(nodes: list[Node], fn: str) -> list[Node]:
    """The calls of fn that are all one arm of an if does."""
    out = []
    for nd in nodes:
        out += [b[0] for b in (nd.body, nd.else_body) if nd.op == "if" and len(b) == 2 and b[0].op == "call" and b[0].sym == fn]
        for b in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)):
            out += asked_first(b, fn)
    return out


def kept_data(mod: "Module") -> dict[str, bytes]:
    """The data no program text can write: every address of it goes only to loads, to the source of a memcpy, to
    comparisons, or is added to, handed round loops and out of regions, or given to a function of the module that does
    no more with it."""
    names: dict[tuple, set] = {}  # (function, value): what it is handed on to, as (function, value); None: anything
    held: dict[tuple, str] = {}

    def look(fn: Func, nodes: list[Node], outer: list[Node]) -> None:
        for nd in nodes:
            op = nd.op.split(".")[0]
            for k, v in enumerate(nd.args if op != "loop" else []):
                to: set = names.setdefault((fn.name, v), set())
                if op in ("exit", "next"):
                    given = [p for p, _, _ in outer[-1 - nd.exit_k].params] if op == "next" else [r.name for r in outer[-1 - nd.exit_k].results]
                    to.add((fn.name, given[k]))
                elif op == "ptradd" and k == 0:
                    to.add((fn.name, nd.results[0].name))
                elif op == "call" and nd.sym in mod.funcs and not any(how for _, _, how in mod.funcs[nd.sym].params):
                    to.add((nd.sym, mod.funcs[nd.sym].params[k][0]))
                elif not (op == "icmp" or (op == "load" and "volatile" not in nd.flags) or (op == "memcpy" and k == 1 and "volatile" not in nd.flags)):
                    to.add(None)
            for p, _, v in nd.params:
                names.setdefault((fn.name, v), set()).add((fn.name, p))
            if op == "symaddr" and nd.args[0] in mod.data:
                held[fn.name, nd.results[0].name] = nd.args[0]
            for arm in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)):
                look(fn, arm, [*outer, nd])

    for fn in mod.funcs.values():
        look(fn, fn.body, [])
    lost = set()
    for at, sym in held.items():
        seen, todo = {at}, [at]
        while todo:
            for to in names.get(todo.pop(), ()):
                if to is None:
                    lost.add(sym)
                elif to not in seen:
                    seen.add(to)
                    todo.append(to)
    return {s: raw for s, raw in mod.data.items() if s not in lost}


def kept_bytes(mod: "Module", addr, nbytes: int):
    """What a load of so many bytes at addr gives where that is a known place in kept data, else None."""
    if not mod.kept:
        return None
    e = z3.simplify(addr)
    at, name = 0, e
    if z3.is_app_of(e, z3.Z3_OP_BADD) and e.num_args() == 2 and z3.is_bv_value(e.arg(0)):
        at, name = e.arg(0).as_long(), e.arg(1)
    raw = mod.kept.get(str(name)[5:]) if z3.is_const(name) and str(name).startswith("addr_") else None
    if raw is None or at + nbytes > len(raw):
        return None
    return bv_val(int.from_bytes(raw[at:at + nbytes], "little"), 8 * nbytes)


ROUNDS = 17


def round_by_round(nd: Node, st: "ExecState", act, ptr_bits: int, base: list[int], ranges: list, mod: "Module", stack: tuple, up: int | None):
    """The state after a loop that starts from a constant and is found to end within ROUNDS rounds, each run from what
    the one before gave; None for any other loop. It is tried on a copy of what is noted of the run."""
    held = [p for p in nd.params if p[1] != "st"]
    if not any(z3.is_bv_value(z3.simplify(st.env[v])) for _, _, v in held) or count_ops_in_nodes(nd.body, "loop") or count_ops_in_nodes(nd.body, "slot"):
        return None

    def run(noted: "Module", base: list[int], ranges: list):
        now = st.clone()
        now.exited, now.exits, now.returned = z3.BoolVal(False), {}, z3.Not(act)
        given = [st.env[v] for _, _, v in held]
        for _ in range(ROUNDS):
            for (p, t, _), v in zip(held, given):
                now.env[p], now.tys[p] = z3.simplify(v), t
            now.nexted, now.next_vals = z3.BoolVal(False), []
            now = exec_nodes(nd.body, now, ptr_bits, base, ranges, mod=noted, stack=stack, up=up)
            if z3.is_false(z3.simplify(now.nexted)) or never(now.nexted):
                now.nexted, now.next_vals = z3.BoolVal(False), []
                return now
            given = now.next_vals
            if not any(z3.is_bv_value(z3.simplify(where(now.nexted, v))) for v in given):
                return None
            given = [where(now.nexted, v) for v in given]
        return None

    trial = copy.copy(mod)
    for f in dataclasses.fields(mod):
        v = getattr(mod, f.name)
        if isinstance(v, (list, set, dict)):
            setattr(trial, f.name, copy.copy(v))
    return run(mod, base, ranges) if run(trial, list(base), list(ranges)) is not None else None


def exec_nodes(
    nodes: list[Node],
    st: ExecState,
    ptr_bits: int,
    slot_base_counter: list[int],
    slot_ranges: list[tuple[int, int]],
    mod: "Module | None" = None,
    stack: tuple[str, ...] = (),
    up: int | None = None,
) -> ExecState:
    """Runs nodes symbolically. A call to a function of `mod` runs its body, so a call and a copy
    of what it calls compare equal; a call back into `stack` (recursion) stays an observable event.
    `up`: in a function that is run so, how many regions of it are around these nodes. Its return leaves them and the
    body, as the `exit` of a copy does."""
    inner_up = None if up is None else up + 1
    # The memory as it is if this place is reached: then so was every store before it in this list. It is what a load
    # reads, without the conditions st.mem has to carry. Whatever else touches memory starts it anew.
    live = of = st.mem
    for nd in nodes:
        if st.mem is not of:
            live = of = st.mem
        act = active_cond(st)
        op_full = nd.op
        base_op = op_full.replace(".nt", "")
        is_nt = op_full.endswith(".nt")
        op, _, sub = base_op.partition(".")
        callee = mod.funcs.get(nd.sym) if mod and op in ("call", "tailcall") else None
        deep = callee is not None and 0 < stack.count(callee.name) <= mod.unfold.get(callee.name, 0)
        if callee is not None and not deep and (callee.name in stack or callee.name in mod.cut):
            callee = None
        if op == "call" and callee is None and mod and nd.sym in mod.leads and "itself" not in nd.flags:
            callee = mod.leads[nd.sym]
        if op == "call" and callee is None and mod and mod.prune and never(act):
            for r in nd.results:  # nobody asks what a call that is not made gives
                if r.ty != "st":
                    st.env[r.name], st.tys[r.name] = bv_val(0, ty_bits(r.ty, ptr_bits)), r.ty
            continue
        show_slots(mod, st, nd, op, callee is not None)
        if mod is not None and (op == "loop" or (op in ("call", "tailcall", "calli", "newctx", "swapctx") and callee is None)) and frees(mod, nd):
            mod.span += 1

        # Skip pure state-only results mapping
        if op == "const":
            rt = nd.results[0].ty
            bits = ty_bits(rt, ptr_bits)
            lit = nd.args[0]
            v = float_bits(lit, bits) if rt in ("f32", "f64") else parse_int_lit(lit)
            st.env[nd.results[0].name] = bv_val(v, bits)
            st.tys[nd.results[0].name] = rt
            continue

        if op == "slot":
            sz = parse_int_lit(nd.attrs.get("size", "8"))
            al = parse_int_lit(nd.attrs.get("align", "8"))
            # Allocate disjoint non-zero slot addresses in a dedicated private region
            cur = slot_base_counter[0]
            cur = (cur + max(al, 16) - 1) & ~(max(al, 16) - 1)
            slot_base_counter[0] = cur + max(sz, 16) + 64
            if mod.slot_plan is not None:
                cur += region_of(ptr_bits)[2] - region_of(ptr_bits)[0]
                for i, (at, size, loc) in enumerate(mod.slot_plan):
                    if size == sz and loc == nd.loc and at % max(al, 16) == 0:
                        cur, mod.slot_plan = at, mod.slot_plan[i + 1:]
                        break
            SLOTS[cur] = sz
            slot_ranges.append((cur, sz))
            mod.slots.append((cur, sz, nd.loc))
            addr = bv_val(cur, ptr_bits)
            # Zero-fill on creation (unless explicitly uninitialized in synthetic test)
            if "no_zero_fill" not in nd.flags and nd.attrs.get("zfill", "1") != "0":
                new_mem = z3_fill_mem(st.mem, addr, z3.BitVecVal(0, 8), sz, cur)
                st.mem = z3.If(act, new_mem, st.mem)
            else:
                # Uninitialized bytes are fresh symbolic values (never assumed 0)
                if sz <= 64:
                    m = st.mem
                    for k in range(sz):
                        m = z3_store(m, bv_val(cur + k, ptr_bits), z3.FreshConst(z3.BitVecSort(8), f"uninit_{k}"), 1, cur)
                    st.mem = z3.If(act, m, st.mem)
            p_res = [r for r in nd.results if r.ty != "st"][0]
            st.env[p_res.name] = addr
            st.tys[p_res.name], st.tys["root", p_res.name] = p_res.ty, cur
            continue

        if op == "load":
            val_res = [r for r in nd.results if r.ty != "st"][0]
            addr = st.env[nd.args[0]]
            nb = ty_bytes(val_res.ty, ptr_bits)
            note_access(mod, nd, act, addr, nb, ptr_bits, False)
            root, al = root_of(st, nd.args[0]), parse_int_lit(nd.attrs.get("align", "1"))
            bound(mod, act, addr, nb, root, al)
            mod.ranges.append((len(mod.trace), mod.span, act, addr, nb, True, root))
            v = kept_bytes(mod, addr, nb) if val_res.ty in TY_INT_BITS and "volatile" not in nd.flags else None
            if v is None:
                v = where(act, z3_load(live, addr, nb, root, al))
            st.env[val_res.name] = v
            st.tys[val_res.name] = val_res.ty
            if "volatile" in nd.flags:
                note_event(mod, Event(act, [bv_val(0x101, 16), addr]))
            continue

        if op == "store":
            addr = st.env[nd.args[0]]
            val = st.env[nd.args[1]]
            vt = st.tys[nd.args[1]]
            nb = ty_bytes(vt, ptr_bits)
            note_access(mod, nd, act, addr, nb, ptr_bits, True)
            root, al = root_of(st, nd.args[0]), parse_int_lit(nd.attrs.get("align", "1"))
            bound(mod, act, addr, nb, root, al)
            mod.ranges.append((len(mod.trace), mod.span, act, addr, nb, False, root))
            new_mem = z3_store(st.mem, addr, val, nb, root, al)
            live = new_mem if live is st.mem else z3_store(live, addr, val, nb, root, al)
            st.mem = of = z3.If(act, new_mem, st.mem)
            if "volatile" in nd.flags:
                note_event(mod, Event(act, [bv_val(0x102, 16), addr, val]))
            continue

        if op == "ptradd":
            a = st.env[nd.args[0]]
            b = st.env[nd.args[1]]
            st.env[nd.results[0].name] = a + b
            mod.places.append(a + b)
            st.tys[nd.results[0].name], st.tys["root", nd.results[0].name] = "ptr", root_of(st, nd.args[0])
            continue

        if op == "memcpy":
            dst = st.env[nd.args[0]]
            src = st.env[nd.args[1]]
            sz_expr = st.env[nd.args[2]]
            sz_i = const_of(sz_expr)
            if sz_i is not None:
                to, of_ = root_of(st, nd.args[0]), root_of(st, nd.args[1])
                if sz_i:
                    bound(mod, act, dst, sz_i, to)
                    bound(mod, act, src, sz_i, of_)
                    mod.ranges += [(len(mod.trace), mod.span, act, x, sz_i, False, r) for x, r in ((dst, to), (src, of_))]
                    st.mem = z3.If(act, z3_copy_mem(st.mem, dst, src, sz_i, to, of_), st.mem)
            else:
                unknown_code(mod, st, act, [bv_val(0x201, 16), dst, src, sz_expr])
            continue

        if op == "memset":
            dst = st.env[nd.args[0]]
            val8 = st.env[nd.args[1]]
            sz_expr = st.env[nd.args[2]]
            sz_i = const_of(sz_expr)
            if sz_i is not None:
                if sz_i:
                    bound(mod, act, dst, sz_i, root_of(st, nd.args[0]))
                    mod.ranges.append((len(mod.trace), mod.span, act, dst, sz_i, False, root_of(st, nd.args[0])))
                    st.mem = z3.If(act, z3_fill_mem(st.mem, dst, val8, sz_i, root_of(st, nd.args[0])), st.mem)
            else:
                unknown_code(mod, st, act, [bv_val(0x202, 16), dst, val8, sz_expr])
            continue

        if op == "fact":
            v = st.env[nd.args[0]]
            lo, hi = (bv_val(parse_int_lit(nd.attrs[k]), v.size()) for k in ("lo", "hi"))
            if mod is not None:
                mod.claims.append(z3.Implies(act, z3.ULE(v - lo, hi - lo)))
            continue

        if op == "readable":
            p, n = (st.env[a] for a in nd.args)
            if mod is not None:
                mod.claims.append(z3.Implies(act, said_readable(p, n, root_of(st, nd.args[0]))))
                mod.readable.append((mod.span, act, p, n))
            continue

        if op == "trapif":
            cond_v = st.env[nd.args[0]]
            cond_b = cond_v == 1
            code = parse_int_lit(nd.attrs["code"] if "code" in nd.attrs else nd.args[1])
            fire = z3.And(act, cond_b)
            st.trap_code = z3.If(fire, bv_val(code, 32), st.trap_code)
            st.trapped = z3.Or(st.trapped, fire)
            continue

        if op == "trap":
            code = parse_int_lit(nd.attrs["code"] if "code" in nd.attrs else nd.args[0])
            st.trap_code = z3.If(act, bv_val(code, 32), st.trap_code)
            st.trapped = z3.Or(st.trapped, act)
            continue

        if op == "return":
            vals = [st.env[a] for a in nd.args if not a.startswith("$") and st.tys.get(a) != "st"]
            give_back(mod, st, act, vals, up)
            continue

        if op == "exit":
            vals = [st.env[a] for a in nd.args if not a.startswith("$") and st.tys.get(a) != "st"]
            add_exit(st, nd.exit_k, act, vals)
            st.exited = z3.Or(st.exited, act)
            continue

        if op == "next":
            vals = [st.env[a] for a in nd.args if not a.startswith("$") and st.tys.get(a) != "st"]
            st.next_vals = merge_lists(act, vals, st.next_vals)
            st.nexted = z3.Or(st.nexted, act)
            continue

        if op == "if":
            cond_b = st.env[nd.args[0]] == 1
            arms = []
            for body, taken in ((nd.body, cond_b), (nd.else_body, z3.Not(cond_b))):
                arm = st.clone()
                arm.exited, arm.exits = z3.BoolVal(False), {}
                arm.returned = z3.Not(z3.And(act, taken))  # nothing in the arm happens unless it is reached
                arm = exec_nodes(body, arm, ptr_bits, slot_base_counter, slot_ranges, mod=mod, stack=stack, up=inner_up)
                arm.returned = z3.If(z3.And(act, taken), arm.returned, st.returned)
                arms.append(arm)
            merged = merge_states(cond_b, *arms)
            merged.exited, merged.exits = st.exited, dict(st.exits)
            end_region(merged, nd, arms, act)
            st = merged
            continue

        if op == "switch":
            sel = st.env[nd.args[0]]
            hits = [sel == bv_val(v, sel.size()) if v >> sel.size() == 0 else z3.BoolVal(False) for v, _ in nd.cases]
            runs = []
            for body, taken in [*zip([b for _, b in nd.cases], hits), (nd.default_body, z3.Not(z3.Or(*hits)))]:
                arm = st.clone()
                arm.exited, arm.exits = z3.BoolVal(False), {}
                arm.returned = z3.Not(z3.And(act, taken))
                arm = exec_nodes(body, arm, ptr_bits, slot_base_counter, slot_ranges, mod=mod, stack=stack, up=inner_up)
                arm.returned = z3.If(z3.And(act, taken), arm.returned, st.returned)
                runs.append(arm)
            merged = runs[-1]
            for hit, arm in zip(hits, runs):
                merged = merge_states(hit, arm, merged)
            merged.exited, merged.exits = st.exited, dict(st.exits)
            end_region(merged, nd, runs, act)
            st = merged
            continue

        if op == "block":
            inner = st.clone()
            inner.exited, inner.exits = z3.BoolVal(False), {}
            inner.returned = z3.Not(act)
            inner = exec_nodes(nd.body, inner, ptr_bits, slot_base_counter, slot_ranges, mod=mod, stack=stack, up=inner_up)
            done = inner.clone()
            done.returned = z3.If(act, inner.returned, st.returned)
            done.exited, done.exits = st.exited, dict(st.exits)
            end_region(done, nd, [inner], act)
            st = done
            continue

        if op == "loop" and mod.rounds:
            ran = round_by_round(nd, st, act, ptr_bits, slot_base_counter, slot_ranges, mod, stack, inner_up)
            if ran is not None:
                done = ran.clone()
                done.returned = z3.If(act, ran.returned, st.returned)
                done.exited, done.exits = st.exited, dict(st.exits)
                end_region(done, nd, [ran], act)
                st = done
                continue

        if op == "loop":
            # One round from any state stands for them all (LoopRun)
            k = len(mod.loops)
            val_params = [(p, t, iv) for p, t, iv in nd.params if t != "st"]
            run = LoopRun(act, [st.env[iv] for _, _, iv in val_params], st.mem)
            mod.loops.append(run)
            mod.trace.append(("enter", k))
            ls = st.clone()
            ls.trapped, ls.trap_code = z3.BoolVal(False), bv_val(0, 32)
            ls.returned, ls.ret_vals = z3.Not(act), []  # nothing in the body happens unless the loop is entered
            ls.exited, ls.exits = z3.BoolVal(False), {}
            ls.nexted, ls.next_vals = z3.BoolVal(False), []
            for idx, (p, t, _) in enumerate(val_params):
                ls.env[p] = z3.BitVec(f"loop{k}_param{mod.side}{idx}", ty_bits(t, ptr_bits))
                ls.tys[p] = t
                run.params.append(ls.env[p])
            ls.mem = run.start = z3.Const(f"loop{k}_mem", st.mem.sort())
            before_it = mod.returns
            run.after = exec_nodes(nd.body, ls, ptr_bits, slot_base_counter, slot_ranges, mod=mod, stack=stack, up=inner_up)

            # The loop ends in a trap, in a return, by leaving more than itself, or here
            how = run.ends = z3.BitVec(f"loop{k}_ends", 2)
            mod.trace.append(("leave", k))
            run.left = z3.Const(f"loop{k}_mem_after", st.mem.sort())
            st.mem = z3.If(act, run.left, st.mem)
            fire = z3.And(act, how == 1)
            st.trapped, st.trap_code = z3.Or(st.trapped, fire), z3.If(fire, z3.BitVec(f"loop{k}_code", 32), st.trap_code)
            back = z3.And(act, how == 2)
            st.ret_vals = merge_lists(back, [z3.BitVec(f"loop{k}_ret{i}", v.size()) for i, v in enumerate(run.after.ret_vals)], st.ret_vals)
            st.returned = z3.Or(st.returned, back)
            # Which way out it takes has a number counted from the innermost: a block around the loop that only one of
            # the two programs has moves how many regions each way leaves, not their order. Where each leads is the
            # program's own text, and that both take the same one has to be proved like the values.
            levels = sorted(run.after.exits.keys() - {0})
            run.after.exits = {levels.index(lv) + 1 if lv else 0: way for lv, way in run.after.exits.items()}
            for turn, (_, vals) in run.after.exits.items():
                if turn > 0:
                    level = levels[turn - 1]
                    out = z3.And(act, how == 3, z3.BitVec(f"loop{k}_levels", 32) == turn)
                    gives = [z3.BitVec(f"loop{k}_out{mod.side}{turn}_{i}", v.size()) for i, v in enumerate(vals)]
                    run.results[turn] = out, gives
                    add_exit(st, level - 1, out, gives)
                    st.exited = z3.Or(st.exited, out)
            for idx, r in enumerate(r for r in nd.results if r.ty != "st"):
                st.env[r.name] = z3.BitVec(f"loop{k}_result{mod.side}{idx}", ty_bits(r.ty, ptr_bits))
                st.tys[r.name] = r.ty
            can = {lv for lv, (w, _) in run.after.exits.items() if not z3.is_false(z3.simplify(w))}
            ways = [how == 1, *([how == 2] if mod.returns > before_it else []), *([how == 0] if 0 in can else []),
                    *(run.results[lv][0] for lv in sorted(can) if lv > 0)]
            mod.claims.append(z3.Implies(act, z3.Or(*ways)))  # a loop ends in one of the ways it has
            run.results[0] = z3.And(act, how == 0), [st.env[r.name] for r in nd.results if r.ty != "st"]
            continue

        if callee is not None:
            sub_st = st.clone()
            sub_st.env, sub_st.tys = {}, {}
            for (pname, pty, _), a in zip(callee.params, nd.args):
                if pty != "st":
                    sub_st.env[pname], sub_st.tys[pname] = st.env[a], pty
                    sub_st.tys["root", pname] = root_of(st, a)
            sub_st.returned = z3.Not(act)  # nothing in the callee happens unless the call is reached
            sub_st.ret_vals = []
            sub_st.exited, sub_st.exits = z3.BoolVal(False), {}
            sub_st.nexted, sub_st.next_vals = z3.BoolVal(False), []
            done = exec_nodes(callee.body, sub_st, ptr_bits, slot_base_counter, slot_ranges, mod=mod,
                              stack=stack + (callee.name,), up=0)
            st.mem, st.trapped, st.trap_code = done.mem, done.trapped, done.trap_code
            _, gives = done.exits.get(0, (None, []))
            if op == "tailcall":
                give_back(mod, st, act, gives, up)
            else:
                for r, v in zip([r for r in nd.results if r.ty != "st"], gives):
                    st.env[r.name], st.tys[r.name] = v, r.ty
            continue

        if op in ("call", "tailcall", "calli", "calli.c"):
            arg_vals = [st.env[a] for a in nd.args if not a.startswith("$") and st.tys.get(a) != "st"]
            # A tail call is the call and its return. A pointer called through is a value, not the name it has here.
            what = f"{'call' if op == 'tailcall' else nd.op} {'' if nd.sym in st.env else nd.sym} {nd.attrs.get('passed', '')}"
            if nd.sym in st.env:
                arg_vals.insert(0, st.env[nd.sym])
            k = unknown_code(mod, st, act, [bv_val(zlib.crc32(what.encode()), 32), *arg_vals])
            if op == "tailcall":  # what it gives is what the function it stands in gives
                tys = [t for t in mod.funcs[stack[-1]].ret_tys if t != "st"]
                gives = [z3.BitVec(f"call{k}_{i}", ty_bits(t, ptr_bits)) for i, t in enumerate(tys)]
                give_back(mod, st, act, gives, up)
                continue
            for idx, r in enumerate(r for r in nd.results if r.ty != "st"):
                st.env[r.name] = z3.BitVec(f"call{k}_{idx}", ty_bits(r.ty, ptr_bits))
                st.tys[r.name] = r.ty
            continue

        if op in ("aload", "astore", "armw", "acas", "fence", "newctx", "swapctx"):
            # Other threads may run here: an event that sees memory, may change it, and gives anything
            given = [st.env[a] for a in nd.args if not a.startswith("$")]
            vals = [r for r in nd.results if r.ty != "st"]
            what = " ".join([op_full, *(r.ty for r in vals)])
            k = unknown_code(mod, st, act, [bv_val(zlib.crc32(what.encode()), 32), *given])
            for idx, r in enumerate(vals):
                st.env[r.name], st.tys[r.name] = z3.BitVec(f"call{k}_{idx}", ty_bits(r.ty, ptr_bits)), r.ty
            continue

        if op == "symaddr":
            r = nd.results[0]
            st.env[r.name], st.tys[r.name] = z3.BitVec(f"addr_{nd.args[0]}", ptr_bits), r.ty
            st.tys["root", r.name] = OUT
            mod.symbols.add(nd.args[0])
            continue

        if exec_lanes(st, nd, op, sub, base_op):
            continue

        if op in ("fneg", "fabs"):  # exact, NaN or not: the sign bit alone
            a, r = st.env[nd.args[0]], nd.results[0]
            sign = bv_val(1 << (a.size() - 1), a.size())
            st.env[r.name], st.tys[r.name] = (a ^ sign if op == "fneg" else a & ~sign), r.ty
            continue

        if op in ("fadd", "fsub", "fmul", "fdiv", "fmin", "fmax", "fsqrt", "fext", "ftrunc", "itof", "fcvt", "fcmp"):
            given, r = [st.env[a] for a in nd.args if not a.startswith("$")], nd.results[0]
            st.env[r.name] = unknown_fn(f"{base_op}_to{ty_bits(r.ty, ptr_bits)}", given, z3.BitVecSort(ty_bits(r.ty, ptr_bits)))
            st.tys[r.name] = r.ty
            if op == "fcvt" and not is_nt:
                fire = z3.And(act, unknown_fn(f"{base_op}_to{ty_bits(r.ty, ptr_bits)}_traps", given, z3.BoolSort()))
                st.trap_code = z3.If(fire, bv_val(0xFFFFFFFF, 32), st.trap_code)
                st.trapped = z3.Or(st.trapped, fire)
            continue

        if op in ("addo", "subo", "mulo"):
            a, b = st.env[nd.args[0]], st.env[nd.args[1]]
            w = a.size()
            more = w if op == "mulo" else 1
            ext = z3.SignExt if sub == "s" else z3.ZeroExt
            xa, xb = ext(more, a), ext(more, b)
            wide = xa + xb if op == "addo" else xa - xb if op == "subo" else xa * xb
            low = z3.Extract(w - 1, 0, wide)
            for r, v in zip(nd.results, (low, z3.If(wide != ext(more, low), bv_val(1, 1), bv_val(0, 1)))):
                st.env[r.name], st.tys[r.name] = v, r.ty
            continue

        if op == "mulhi":
            r = nd.results[0]
            st.env[r.name], st.tys[r.name] = eval_mulhi(mod, sub == "s", st.env[nd.args[0]], st.env[nd.args[1]]), r.ty
            continue

        # Pure scalar ALU / conversions / comparisons
        if op in ("add", "sub", "mul", "and", "or", "xor", "shl", "shr", "rotl", "rotr", "div", "rem"):
            a = st.env[nd.args[0]]
            b = st.env[nd.args[1]]
            bits = a.size()
            if op == "add":
                r = a + b
            elif op == "sub":
                r = a - b
            elif op == "mul":
                r = a * b
                mod.prods.append((a, b))
            elif op == "and":
                r = a & b
            elif op == "or":
                r = a | b
            elif op == "xor":
                r = a ^ b
            elif op == "shl":
                k = const_of(shift_amt(b, bits))
                r = a << shift_amt(b, bits) if k is None else a * bv_val(1 << k, bits)
            elif op == "shr":
                sa = shift_amt(b, bits)
                r = a >> sa if sub == "s" else z3.LShR(a, sa)
            elif op == "rotl":
                sa = shift_amt(b, bits)
                r = z3.RotateLeft(a, sa)
            elif op == "rotr":
                sa = shift_amt(b, bits)
                r = z3.RotateRight(a, sa)
            elif op in ("div", "rem"):
                signed = sub == "s"
                if not is_nt:
                    zdiv = b == 0
                    ovf = (
                        z3.And(a == bv_val(1 << (bits - 1), bits), b == bv_val(-1, bits))
                        if signed
                        else z3.BoolVal(False)
                    )
                    fire = z3.And(act, z3.Or(zdiv, ovf))
                    st.trap_code = z3.If(fire, bv_val(0xFFFFFFFF, 32), st.trap_code)
                    st.trapped = z3.Or(st.trapped, fire)
                r = eval_div(mod, signed, a, b, op == "rem")
            st.env[nd.results[0].name] = r
            st.tys[nd.results[0].name] = nd.results[0].ty
            continue

        if op == "clz":
            a = st.env[nd.args[0]]
            st.env[nd.results[0].name] = z3_clz(a, a.size())
            st.tys[nd.results[0].name] = nd.results[0].ty
            continue
        if op == "ctz":
            a = st.env[nd.args[0]]
            st.env[nd.results[0].name] = z3_ctz(a, a.size())
            st.tys[nd.results[0].name] = nd.results[0].ty
            continue
        if op == "popcnt":
            a = st.env[nd.args[0]]
            st.env[nd.results[0].name] = z3_popcnt(a, a.size())
            st.tys[nd.results[0].name] = nd.results[0].ty
            continue
        if op == "bswap":
            a = st.env[nd.args[0]]
            st.env[nd.results[0].name] = z3_bswap(a, a.size())
            st.tys[nd.results[0].name] = nd.results[0].ty
            continue

        if op == "icmp":
            a = st.env[nd.args[0]]
            b = st.env[nd.args[1]]
            cb = eval_icmp(sub, a, b)
            mod.cmps.append((a, b))
            st.env[nd.results[0].name] = z3.If(cb, bv_val(1, 1), bv_val(0, 1))
            st.tys[nd.results[0].name] = "i1"
            continue

        if op == "select":
            c = st.env[nd.args[0]] == 1
            a = st.env[nd.args[1]]
            b = st.env[nd.args[2]]
            st.env[nd.results[0].name] = z3.If(c, a, b)
            st.tys[nd.results[0].name] = nd.results[0].ty
            continue

        if op in ("zext", "sext", "trunc"):
            a = st.env[nd.args[0]]
            rt = nd.results[0].ty
            rb = ty_bits(rt, ptr_bits)
            ab = a.size()
            if op == "zext":
                r = z3.ZeroExt(rb - ab, a) if rb > ab else a
            elif op == "sext":
                r = z3.SignExt(rb - ab, a) if rb > ab else a
            else:
                r = z3.Extract(rb - 1, 0, a) if rb < ab else a
            st.env[nd.results[0].name] = r
            st.tys[nd.results[0].name] = rt
            continue

        if op == "bitcast":
            a = st.env[nd.args[0]]
            st.env[nd.results[0].name] = a
            st.tys[nd.results[0].name] = nd.results[0].ty
            continue

        raise ValueError(f"unsupported op {nd.op!r} in translation validator")
    return st


def build_func_summary(mod: Module, fn: Func, init_params: list, init_mem):
    """Runs fn from any state, twice: the first run finds the slots and which of them unknown code may see."""
    plan = mod.slot_plan
    mod.shown = set()
    for _ in range(2):
        mod.touched, mod.claims, mod.events, mod.loops, mod.quots, mod.highs, mod.symbols, mod.prods, mod.cmps = [], [], [], [], [], [], set(), [], []
        mod.places = []
        mod.readable, mod.ranges, mod.span = [], [], 0
        mod.trace, mod.slots, mod.bounds, mod.slot_plan = [], [], [], plan
        slot_ranges: list[tuple[int, int]] = []
        env, tys = {}, {}
        for (pname, pty, _), v in zip([p for p in fn.params if p[1] != "st"], init_params):
            env[pname], tys[pname] = v, pty
            if pty == "ptr":
                tys["root", pname] = OUT
        no = z3.BoolVal(False)
        st = ExecState(env, tys, init_mem, no, bv_val(0, 32), no, [], no, {}, no, [])
        base = [region_of(mod.ptr_bits)[0] + (0x1000_0000 if mod.ptr_bits == 64 else 0x100_0000)]
        out = exec_nodes(fn.body, st, mod.ptr_bits, base, slot_ranges, mod=mod, stack=(fn.name,))
    return out, slot_ranges


class Unlike(Exception):
    pass


def relate_loops(b_mod: Module, a_mod: Module, solver, fixed, to_prove: list, own: list[tuple[int, int]], timeout_ms: int, blur: bool, few: bool = False, ordered: bool = False) -> str | None:
    """Two programs whose loops go round together but carry different values: a slot that became a parameter, a
    parameter that is gone. What holds between the two states at the start of every round is guessed as all
    equalities of a few shapes; those false at the entry, or false after a round from a state where all of them
    hold, are dropped until none is. The same for what the loops leave behind. None, or what is not proved.
    `few`: only the guesses of a pass that adds parameters behind the ones there were, for a guess that is false can
    take long to refute. `ordered`: also that what BEFORE carries or leaves is at most, or below, a value from before
    the loop that it compares something with, for a pass that leaves out checks the order of values decides.

    Why this proves anything: a guess is assumed only for what comes after the place that establishes it, in the
    order of the text. Take a real run and the first point where an obligation of it fails; the values of that
    run, at the rounds it is in, satisfy everything assumed up to there, so the obligation was not proved. For the
    same reason guesses cannot contradict each other: the state at the entry satisfies them all."""
    if b_mod.trace != a_mod.trace:
        return "FAIL loops and events in another order"
    cells = []  # the parts of the slots only BEFORE has that may be a value of AFTER
    for at, size in own:
        for nb in (1, 2, 4, 8, 16):
            if size <= 64 and size % nb == 0:
                cells += [(at + o, nb) for o in range(0, size, nb)]

    base = list(solver.assertions())
    divs, ndivs = division_forms([b_mod, a_mod]), len(b_mod.quots)
    seen: dict = {}
    plain: dict = {}
    defs: list = []  # (a name, what it stands for); no name defined here is left in what others stand for

    def clear(f):
        """f without the names that are defined."""
        if f.get_id() not in plain:
            plain[f.get_id()] = f, z3.simplify(f)  # f too, so that its number stays its own
        if not defs:
            return plain[f.get_id()][1]
        g = z3.simplify(z3.substitute(plain[f.get_id()][1], *defs))
        h = divided_by_known(b_mod, g, seen)
        return g if z3.eq(g, h) else z3.simplify(h)

    def assume(assumed: list, when, claims: list, fresh: list, mem) -> None:
        """Takes the claims as holding from here on. An equality with a name nothing was said of yet (`fresh`: what
        this loop carries or leaves, and the slots then) defines it, whether the loop is reached or not: where it
        is not, the name stands for nothing of the run."""
        names = {str(v) for v in fresh} | {f"{mem}_{at + o:x}" for at, size in own for o in range(size if size <= 64 else 0)}
        for c in claims:
            e = clear(c)
            if z3.is_eq(e):
                for x, y in (e.children(), e.children()[::-1]):
                    if z3.is_const(x) and str(x) in names and not any(z3.eq(x, v) for v in z3util.get_vars(y)):
                        defs[:] = [(v, z3.simplify(z3.substitute(t, (x, y)))) for v, t in defs] + [(x, y)]
                        break
                else:
                    assumed.append(z3.Implies(when, c))
            elif not z3.is_true(e):
                assumed.append(z3.Implies(when, c))

    def ask(assumed: list, *more):
        """A solver of its own for each question: it may then put equal things for each other first."""
        one = z3.Solver()
        one.set("timeout", timeout_ms)
        fs = divided([clear(f) for f in [*base, *assumed, *more]])
        one.add(*([blurred(f) for f in fs] if blur else fs))
        return one.check(), one

    def parts(fs: list) -> list:
        """The ways it may go wrong, one by one: a disjunction, or one under a condition, taken apart."""
        out = []
        for f in fs:
            if z3.is_or(f):
                out += parts(f.children())
            elif z3.is_and(f) and f.num_args() == 2 and z3.is_or(f.arg(1)):
                out += [z3.And(f.arg(0), g) for g in parts([f.arg(1)])]
            else:
                out.append(f)
        return out

    def divided(fs: list) -> list:
        """Divisions by a constant that AFTER writes as multiplications, written so in BEFORE's terms too."""
        nonlocal divs, ndivs
        if len(b_mod.quots) != ndivs:
            divs, ndivs = division_forms([b_mod, a_mod]), len(b_mod.quots)
        for when, q, form in divs:  # in the order met: a later one may hold an earlier one
            if z3.is_true(clear(when)):
                fs = [z3.substitute(f, (clear(q), clear(form))) for f in fs]
        return [z3.simplify(f) for f in fs]

    def read(mem, cell):
        return z3_load(mem, bv_val(cell[0], b_mod.ptr_bits), cell[1], next(at for at, n in own if at <= cell[0] < at + n))

    def shapes(b_sorts: list, a_sorts: list, entry: "LoopRun | None", a_entry: "LoopRun | None", mem) -> list:
        """The guesses, each a function of (values of BEFORE, its memory, values of AFTER)."""
        out = []
        if few:
            return [lambda b, m, a, i=i: a[i] == b[i] for i, (t, u) in enumerate(zip(b_sorts, a_sorts)) if t == u]
        for j, t in enumerate(a_sorts):
            out += [lambda b, m, a, i=i, j=j: a[j] == b[i] for i, u in enumerate(b_sorts) if u == t]
            out += [lambda b, m, a, c=c, j=j: a[j] == read(m, c) for c in cells if 8 * c[1] == t]
            if a_entry:
                out.append(lambda b, m, a, j=j: a[j] == a_entry.init[j])
        for i, t in enumerate(b_sorts):
            out += [lambda b, m, a, c=c, i=i: b[i] == read(m, c) for c in cells if 8 * c[1] == t]
            if entry:
                out.append(lambda b, m, a, i=i: b[i] == entry.init[i])
        out += [lambda b, m, a, c=c: read(m, c) == read(mem, c) for c in cells if c[1] == 8 or (c[0], c[1]) in own]
        return out

    def older(x, k: int) -> bool:
        """Whether x is a number, or one name the program had before it came to loop k: it is the same in every round."""
        x = z3.simplify(x)
        name = re.fullmatch(r"arg\d+|loop(\d+)_(?:param|out|result)\w+", str(x)) if z3.is_const(x) else None
        return z3.is_bv_value(x) or bool(name) and (name[1] is None or int(name[1]) < k)

    def left_with(k: int, lv: int) -> list:
        """The guesses that loop k, left by lv regions, gives what each program had before it."""
        bv, av = (m.loops[k].after.exits.get(lv, (None, []))[1] for m in (b_mod, a_mod))
        return ([lambda b, m, a, i=i, v=v: b[i] == v for i, v in enumerate(bv) if older(v, k)]
                + [lambda b, m, a, j=j, v=v: a[j] == v for j, v in enumerate(av) if older(v, k)])

    def carried_products(k: int, bl, al) -> list:
        """The guesses that a parameter of AFTER is a product BEFORE makes of one of its own in loop k and of a
        value from before it (the pass "strength")."""
        out = []
        for i, p in enumerate(bl.params):
            for x, y in b_mod.prods:
                for u, v, first in ((x, y, True), (y, x, False)):  # written in BEFORE's order, so that the two look alike
                    if z3.eq(z3.simplify(u), z3.simplify(p)) and older(v, k):
                        new = [lambda b, m, a, i=i, j=j, v=v, first=first: a[j] == (b[i] * v if first else v * b[i])
                               for j, q in enumerate(al.params) if q.size() == p.size() and (j >= len(bl.params) or not few)]
                        products.extend(new)
                        out += new
        return out

    def linear(e):
        """e with shifts by a number written as products, also once simplified: what multiplying out can take apart."""
        done: dict[int, tuple] = {}
        def go(t):
            if t.get_id() not in done:
                u = t.decl()(*map(go, t.children())) if t.num_args() and z3.is_app(t) and not z3.is_array(t) else t
                w = u.size() if z3.is_bv(u) else 0
                if z3.is_app_of(u, z3.Z3_OP_BSHL) and z3.is_bv_value(u.arg(1)) and u.arg(1).as_long() < w:
                    u = u.arg(0) * bv_val(1 << u.arg(1).as_long(), w)
                elif (z3.is_app_of(u, z3.Z3_OP_CONCAT) and u.num_args() == 2 and z3.is_bv_value(u.arg(1)) and u.arg(1).as_long() == 0
                      and z3.is_app_of(u.arg(0), z3.Z3_OP_EXTRACT) and u.arg(0).params() == [w - 1 - u.arg(1).size(), 0] and u.arg(0).arg(0).size() == w):
                    u = u.arg(0).arg(0) * bv_val(1 << u.arg(1).size(), w)
                done[t.get_id()] = t, u
            return done[t.get_id()][1]
        return go(e)

    def walking(k: int, bl, al) -> list:
        """The guesses that a parameter of AFTER is an address BEFORE makes in loop k of what it carries and of values
        from before it (the pass "walk")."""
        out, own_names = [], {str(p): i for i, p in enumerate(bl.params)}
        for t in {z3.simplify(p).get_id(): p for p in b_mod.places}.values():
            names = {str(v) for v in z3util.get_vars(t)}
            if not names & set(own_names) or not all(str(v) in own_names or older(v, k) for v in z3util.get_vars(t)):
                continue
            new = [lambda b, m, a, j=j, t=t: a[j] == z3.substitute(t, *zip(bl.params, b))
                   for j, q in enumerate(al.params) if q.size() == t.size() and (j >= len(bl.params) or not few)]
            products.extend(new)
            out += new
        return out

    def bounds_of(k: int, params: list) -> list:
        """The guesses that a value BEFORE carries round loop k, or leaves it with, stays below something older."""
        def from_before(x) -> bool:
            vs = z3util.get_vars(x)
            return bool(vs) and all(z3.is_bv(v) and older(v, k) for v in vs)

        tops, out = {}, []
        for pair in b_mod.cmps:
            x, y = (z3.simplify(v) for v in pair)
            for x, y in ((x, y), (y, x)):
                if x.get_id() not in tops and len(tops) < 16 and from_before(x) and not from_before(y) and not z3.is_bv_value(y):
                    tops[x.get_id()] = x
        for i, p in enumerate(params):
            for x in tops.values():
                if x.size() == p.size() and p.size() > 8:
                    out += [lambda b, m, a, i=i, x=x: z3.ULE(b[i], x), lambda b, m, a, i=i, x=x: z3.ULT(b[i], x)]
        return out

    products: list = []

    def by_cases(e, when, depth: int = 6) -> bool:
        """Whether e holds by multiplying out, (i + 1) * n = i * n + n, on each side of the conditions in it on
        which `when` can hold."""
        if z3.is_false(when):
            return True
        for _ in range(3):  # what `when` says is so, said of e: a part found true may make another one plain
            says = when.children() if z3.is_and(when) else [when]
            e = z3.simplify(z3.substitute(e, *((x.arg(0), z3.BoolVal(False)) if z3.is_not(x) else (x, z3.BoolVal(True)) for x in says if not z3.is_true(x))))
        e = z3.simplify(linear(e), som=True)
        if z3.is_true(e) or z3.is_false(e) or depth == 0:
            return z3.is_true(e)
        todo, seen = [e], set()
        while todo:
            t = todo.pop(0)
            if z3.is_app_of(t, z3.Z3_OP_ITE):
                return all(by_cases(z3.substitute(e, (t.arg(0), z3.BoolVal(side))), z3.simplify(z3.substitute(when, (t.arg(0), z3.BoolVal(side)))), depth - 1)
                           for side in (True, False))
            if t.get_id() not in seen:
                seen.add(t.get_id())
                todo += t.children()
        return False

    sizes = lambda vals: [v.size() for v in vals]
    heads, tails = [], []
    for k, (bl, al) in enumerate(zip(b_mod.loops, a_mod.loops)):
        heads.append(shapes(sizes(bl.params), sizes(al.params), bl, al, bl.mem) + (carried_products(k, bl, al) if len(al.params) > len(bl.params) else [])
                     + (walking(k, bl, al) if len(al.params) > len(bl.params) or not few else [])
                     + (bounds_of(k, bl.params) if ordered else []))
        tails.append({lv: shapes(sizes(v), sizes(al.results[lv][1]), None, None, bl.mem) + left_with(k, lv) + (bounds_of(k, v) if ordered else [])
                      for lv, (_, v) in bl.results.items() if lv in al.results})

    def settle(assumed: list, when, guesses: list, b: list, mem, a: list, n: tuple[int, int]) -> bool:
        """Drops the guesses that are not proved of this state. Whether any was."""
        full = (len(b), len(a)) == n
        claims = [(g, g(b, mem, a) if full else z3.BoolVal(False)) for g in guesses]
        plainly = [g for g, c in claims if any(g is p for p in products) and by_cases(clear(c), clear(when))]
        claims = [(g, c) for g, c in claims if not any(g is p for p in plainly)]
        dropped = False
        while claims:
            res, one = ask(assumed, when, z3.Not(z3.And(*(c for _, c in claims))))
            model = one.model() if res == z3.sat else None
            if res == z3.unsat:
                break
            keep = [(g, c) for g, c in claims if model is not None and z3.is_true(model.eval(blurred(divided([clear(c)])[0]) if blur else divided([clear(c)])[0], model_completion=True))]
            if model is None:  # not decided together: one at a time
                keep = [(g, c) for g, c in claims if ask(assumed, when, z3.Not(c))[0] == z3.unsat]
            if len(keep) == len(claims):
                keep = []
            claims, dropped = keep, True
        guesses[:] = [g for g in guesses if any(g is p for p in plainly) or any(g is h for h, _ in claims)]
        return dropped

    def walk(prove) -> bool | str:
        """Once through the text; what is assumed grows on the way."""
        dropped, assumed = False, []
        defs.clear()
        for place, (what, k) in enumerate([*b_mod.trace, ("end", 0)]):
            if prove:
                for bad in parts([*(z3.Not(c) for at, c in to_prove if at == place), *fixed(what, k)]):
                    res, one = ask(assumed, bad)
                    if res != z3.unsat:
                        if os.environ.get("GIR_TV_SHOW"):
                            print(z3.simplify(clear(bad)), "\n", one.model() if res == z3.sat else "")
                        return f"FAIL {'counterexample' if res == z3.sat else 'unknown'} at {what} {k}"
                    assumed.append(z3.Not(bad))  # shown here, so it may help from here on
            if what not in ("enter", "leave"):
                continue
            bl, al = b_mod.loops[k], a_mod.loops[k]
            n = len(bl.params), len(al.params)
            if what == "enter":
                dropped |= settle(assumed, bl.act, heads[k], bl.init, bl.mem, al.init, n)
                assume(assumed, bl.act, [g(bl.params, bl.start, al.params) for g in heads[k]], bl.params + al.params, bl.start)
                continue
            on = z3.And(bl.act, z3.Not(bl.after.trapped))
            dropped |= settle(assumed, z3.And(on, bl.after.nexted), heads[k], bl.after.next_vals, bl.after.mem, al.after.next_vals, n)
            for lv, guesses in tails[k].items():
                (bw, bv), (aw, av) = (m.after.exits.get(lv, (z3.BoolVal(False), [])) for m in (bl, al))
                when, gives = bl.results[lv]
                n = len(gives), len(al.results[lv][1])
                dropped |= settle(assumed, z3.And(on, bw), guesses, bv, bl.after.mem, av, n)
                assume(assumed, when, [g(gives, bl.left, al.results[lv][1]) for g in guesses],
                       gives + al.results[lv][1] if len(bl.results) == 1 else [], bl.left if len(bl.results) == 1 else None)
        return dropped

    while walk(prove=False):
        pass
    last = walk(prove=True)
    return last if isinstance(last, str) else "FAIL a guess fell late" if last else None


def verify_func(b_mod: Module, a_mod: Module, fname: str, timeout_ms: int, related: bool = False) -> tuple[bool, str]:
    """`related`: the loops may carry other values in the two programs; see relate_loops."""
    bf = b_mod.funcs[fname]
    if fname not in a_mod.funcs:
        return False, f"{fname}: missing in AFTER"
    af = a_mod.funcs[fname]
    bp = [(n, t) for n, t, _ in bf.params if t != "st"]
    ap = [(n, t) for n, t, _ in af.params if t != "st"]
    if [t for _, t in bp] != [t for _, t in ap]:
        return False, f"{fname}: parameter signature changed"

    pb = b_mod.ptr_bits
    init_params = [z3.BitVec(f"arg{i}", ty_bits(t, pb)) for i, (_, t) in enumerate(bp)]
    init_mem = z3.Array("mem0", z3.BitVecSort(pb), z3.BitVecSort(8))

    for d in (SLOTS, WRITES, LOADS, BLURS):
        d.clear()
    b_mod.side, b_mod.slot_plan, a_mod.side = "", None, "a" if related else ""
    bs, b_slots = build_func_summary(b_mod, bf, init_params, init_mem)
    a_mod.slot_plan = list(b_mod.slots)
    as_, a_slots = build_func_summary(a_mod, af, init_params, init_mem)

    if b_mod.loops and not a_mod.loops:
        return False, f"{fname}: FAIL loop removed without termination proof"
    if len(b_mod.loops) != len(a_mod.loops):
        return False, f"{fname}: FAIL loop count changed ({len(b_mod.loops)} vs {len(a_mod.loops)})"
    if len(b_mod.events) != len(a_mod.events):
        return False, f"{fname}: FAIL observable event count changed ({len(b_mod.events)} vs {len(a_mod.events)})"

    solver = z3.Solver()
    solver.set("timeout", timeout_ms)
    given = [*b_mod.claims, *(c for _, c in b_mod.bounds)]  # of the input alone: a claim of the output proves nothing
    solver.add(*given)
    known = {c.get_id() for c in given}
    to_prove = [(at, c) for at, c in a_mod.bounds if c.get_id() not in known] + may_read(b_mod, a_mod)

    solver.add(*(z3.Implies(when, q == form) for when, q, form in division_forms([b_mod, a_mod])))

    # A structure passed or given back by address is aligned as its type says
    for v, (_, _, how) in zip(init_params, [p for p in bf.params if p[1] != "st"]):
        if how and (al := b_mod.aligns.get(how.split()[1], 1)) > 1:
            solver.add(z3.Extract(al.bit_length() - 2, 0, v) == 0)

    # Pointer arguments and the addresses of symbols lie outside the private slot address region
    given = [p for p, (_, t) in zip(init_params, bp) if t == "ptr"]
    for p in given + [z3.BitVec(f"addr_{s}", pb) for s in sorted(b_mod.symbols | a_mod.symbols)]:
        lo, hi, _ = region_of(pb)
        solver.add(z3.Or(z3.ULT(p, bv_val(lo, pb)), z3.UGE(p, bv_val(hi, pb))))

    # Memory is compared object by object, at any one place of each: outside the slots, and in each slot both have.
    # Loops and unknown code are given the same memory in both, slots and all.
    shared, outside = [OUT, *(o for o, n in b_slots if (o, n) in a_slots)], [OUT]

    def mem_differs(where: list, x, y):
        if z3.eq(x, y):
            return z3.BoolVal(False)
        out = []
        for o in dict.fromkeys(where):
            step = 8 if o == OUT or SLOTS[o] % 8 == 0 else 1
            if o != OUT and SLOTS[o] <= 64:
                spots = [(z3.BoolVal(True), bv_val(o + k, pb)) for k in range(0, SLOTS[o], step)]
            else:
                p = z3.BitVec("probe" if o == OUT else f"probe_{o:x}", pb)
                lo, hi, _ = region_of(pb)
                there = z3.Or(z3.ULT(p, bv_val(lo, pb)), z3.UGE(p, bv_val(hi, pb))) if o == OUT else z3.ULT(p - o, bv_val(SLOTS[o], pb))
                spots = [(z3.And(there, p & (step - 1) == 0), p)]
            for there, p in spots:
                u, v = z3_load(x, p, step, o, step), z3_load(y, p, step, o, step)
                if not z3.eq(u, v):
                    out.append(z3.And(there, u != v))
        return z3.Or(*out)

    def lists_differ(what: str, xs: list, ys: list) -> list:
        if [x.sort() for x in xs] != [y.sort() for y in ys]:
            raise Unlike(what)
        return [x != y for x, y in zip(xs, ys)]

    def exits_differ(x: ExecState, y: ExecState, values: bool) -> list:
        out = []
        for level in sorted(x.exits.keys() | y.exits.keys()):
            (wx, vx), (wy, vy) = (e.exits.get(level, (z3.BoolVal(False), None)) for e in (x, y))
            out.append(wx != wy)
            if values and vx is not None and vy is not None:
                out.append(z3.And(wx, z3.Or(*lists_differ("exit values", vx, vy))))
        return out

    def runs_differ(x: ExecState, y: ExecState, where, values: bool = True) -> list:
        """x and y, from one state, do not come to the same. Without `values`: only how they go on is compared."""
        return [
            x.trapped != y.trapped,
            z3.And(x.trapped, x.trap_code != y.trap_code),
            z3.And(z3.Not(x.trapped), z3.Or(  # after a trap nothing goes on, whatever these say
                x.returned != y.returned,
                z3.And(x.returned, z3.Or(*lists_differ("returned values", x.ret_vals, y.ret_vals))),
                *exits_differ(x, y, values),
                x.nexted != y.nexted,
                z3.And(x.nexted, z3.Or(*lists_differ("next values", x.next_vals, y.next_vals))) if values else z3.BoolVal(False),
            )),
            mem_differs(where, x.mem, y.mem),
        ]

    def events_differ(be: Event, ae: Event) -> list:
        bad = [be.act != ae.act, z3.And(be.act, z3.Or(*lists_differ("an event", be.parts, ae.parts)))]
        if be.mem is not None and ae.mem is not None:
            bad.append(z3.And(be.act, mem_differs(shared, be.mem, ae.mem)))
        return bad

    try:
        if related:
            def fixed(what: str, k: int) -> list:
                """What has to agree at a point of the two programs, whatever their loops carry."""
                if what == "event":
                    return events_differ(b_mod.events[k], a_mod.events[k])
                if what == "end":
                    return runs_differ(bs, as_, outside)
                bl, al = b_mod.loops[k], a_mod.loops[k]
                if what == "enter":
                    return [bl.act != al.act, z3.And(bl.act, mem_differs(shared, bl.mem, al.mem))]
                return [z3.And(bl.act, z3.Or(*runs_differ(bl.after, al.after, shared, values=False)))]

            own = [r for r in b_slots if r not in a_slots]
            grown = not own and any(len(al.params) > len(bl.params) for bl, al in zip(b_mod.loops, a_mod.loops))
            fewer = not own and count_ops_in_nodes(af.body, "trapif") < count_ops_in_nodes(bf.body, "trapif")
            tries = [*([(True, True, True), (False, True, True)] if fewer else []), *([(True, True), (False, True)] if grown else []),
                     (True, False), (False, False)]
            for how in tries:
                why = relate_loops(b_mod, a_mod, solver, fixed, to_prove, own, timeout_ms, *how)
                if why is None:
                    break
            return why is None, f"{fname}: " + (why or "ok (loop relation, inductive step unsat)")
        bad = [*runs_differ(bs, as_, outside), *(z3.Not(c) for _, c in to_prove)]
        for bl, al in zip(b_mod.loops, a_mod.loops):
            bad += [bl.act != al.act, z3.And(bl.act, z3.Or(*lists_differ("loop parameters", bl.init, al.init)))]
            bad.append(z3.And(bl.act, mem_differs(shared, bl.mem, al.mem)))
            bad.append(z3.And(bl.act, z3.Or(*runs_differ(bl.after, al.after, shared))))
        for be, ae in zip(b_mod.events, a_mod.events):
            bad += events_differ(be, ae)
    except Unlike as e:
        return False, f"{fname}: FAIL {e} of another number or type"

    quick = z3.Solver()
    quick.set("timeout", timeout_ms)
    quick.add(*(blurred(z3.simplify(f)) for f in [*solver.assertions(), z3.Or(*bad)]))
    if (res := quick.check()) != z3.unsat:
        solver.add(z3.Or(*bad))
        res = solver.check()
    if res == z3.unsat:
        return True, f"{fname}: ok ({'loop inductive step ' if b_mod.loops else ''}unsat)"
    if res == z3.sat:
        return False, f"{fname}: FAIL counterexample: {solver.model()}"
    return False, f"{fname}: FAIL unknown: {solver.reason_unknown()}"


def on_cycles(mod: Module) -> set[str]:
    """The functions that can come to call themselves."""
    def called(nodes: list[Node]) -> set[str]:
        out = set()
        for nd in nodes:
            if nd.op in ("call", "tailcall"):
                out.add(nd.sym)
            for b in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)):
                out |= called(b)
        return out

    reach = {n: called(f.body) & mod.funcs.keys() for n, f in mod.funcs.items()}
    grown = True
    while grown:
        grown = False
        for n in reach:
            more = set().union(*(reach[c] for c in reach[n])) - reach[n]
            reach[n] |= more
            grown = grown or bool(more)
    return {n for n in reach if n in reach[n]}


def verify_modules(b_mod: Module, a_mod: Module, func_filter: str | None, timeout_ms: int, bare: bool = False) -> tuple[bool, str]:
    """Each function against its namesake. Where the calls of a recursion are followed to a different depth in the
    two (its members copied into each other), it is tried again with every call to a function that is on a cycle in
    AFTER left as an event: two such events are the same call, by the very equality shown for each function of that
    name (induction on the depth of the calls), so all of them must hold. Where a function in AFTER has more calls of
    itself, it is tried with those in BEFORE followed one level, then two: a call is what the body does, so BEFORE
    says the same so written, and the calls left are events by the same induction. Where AFTER asks before it calls what
    the callee asks first, every other call is taken for its `lead` in both. What `one_value` finds is left out
    of both first, unless `bare`."""
    def selfs(mod: Module, fn: str) -> int:
        def count(nodes: list[Node]) -> int:
            return sum((nd.op == "call" and nd.sym == fn) + sum(count(b) for b in (nd.body, nd.else_body, nd.default_body, *(b for _, b in nd.cases)))
                       for nd in nodes)
        return count(mod.funcs[fn].body) if fn in mod.funcs else 0

    for fn in [] if bare else [*b_mod.funcs.values(), *a_mod.funcs.values()]:
        one_value(fn)
    for mod in [] if bare else [b_mod, a_mod]:
        for fn in mod.funcs.values():
            undone(fn, mod, timeout_ms)
    if sum(count_ops_in_nodes(f.body, "loop") for f in b_mod.funcs.values()) > sum(count_ops_in_nodes(f.body, "loop") for f in a_mod.funcs.values()):
        for mod in (b_mod, a_mod):
            for fn in mod.funcs.values():
                fills(fn, mod.ptr_bits, timeout_ms)
    # Both are asked: what AFTER may not write is no promise about BEFORE
    kept = [kept_data(mod) for mod in (b_mod, a_mod)]
    b_mod.kept = a_mod.kept = {s: raw for s, raw in kept[0].items() if kept[1].get(s) == raw}
    targets = [func_filter] if func_filter else sorted(b_mod.funcs.keys())
    if any(fn not in b_mod.funcs for fn in targets):
        return False, f"no function {func_filter} in BEFORE"
    got = {}
    for cut in (set(), on_cycles(a_mod) & on_cycles(b_mod)):
        b_mod.cut = a_mod.cut = cut
        for fn in targets:
            if fn not in got or not got[fn][0]:
                heads = [lead(mod.funcs[fn]) for mod in (b_mod, a_mod)] if cut and fn in a_mod.funcs else [None]
                asked = [asked_first(mod.funcs[fn].body, fn) for mod in (b_mod, a_mod)] if all(heads) else [[], []]
                if len(asked[1]) > len(asked[0]):
                    for nd in (*asked[0], *asked[1]):  # nothing is gained by asking again
                        nd.flags.add("itself")
                    b_mod.leads, a_mod.leads = {fn: heads[0]}, {fn: heads[1]}
                    b_mod.prune = a_mod.prune = True
                    for deep in (0, 1, 2):
                        if deep and (got[fn][0] or selfs(a_mod, fn) <= selfs(b_mod, fn)):
                            break
                        b_mod.unfold = {fn: deep}
                        got[fn] = verify_func(b_mod, a_mod, fn, timeout_ms)
                    b_mod.leads, a_mod.leads, b_mod.unfold = {}, {}, {}
                    b_mod.prune = a_mod.prune = False
                    if got[fn][0]:
                        continue
                    if "FAIL unknown" in got[fn][1]:  # out of time: the ways below know less of the calls, and what
                        got[fn] = (False, got[fn][1] + " (asked before the calls)")  # they find need not be so
                        continue
                got[fn] = verify_func(b_mod, a_mod, fn, timeout_ms)
                if not got[fn][0] and len(b_mod.loops) > len(a_mod.loops):
                    b_mod.rounds = a_mod.rounds = True
                    got[fn] = verify_func(b_mod, a_mod, fn, timeout_ms)
                if not got[fn][0] and a_mod.loops and len(a_mod.loops) == len(b_mod.loops):
                    again = verify_func(b_mod, a_mod, fn, timeout_ms, related=True)
                    got[fn] = again if again[0] else (False, f"{got[fn][1]}; related: {again[1]}")
                for deep in (1, 2) if cut and selfs(a_mod, fn) > selfs(b_mod, fn) > 0 else ():
                    if not got[fn][0]:
                        b_mod.unfold, b_mod.prune, a_mod.prune = {fn: deep}, True, True
                        again = verify_func(b_mod, a_mod, fn, timeout_ms)
                        got[fn] = again if again[0] else (False, f"{got[fn][1]}; {deep} level(s) deep: {again[1]}")
                        b_mod.unfold, b_mod.prune, a_mod.prune = {}, False, False
                b_mod.rounds = a_mod.rounds = False
        if not cut and all(ok for ok, _ in got.values()):
            break
    b_mod.cut = a_mod.cut = set()
    return all(ok for ok, _ in got.values()), "\n".join(m for _, m in got.values())


# ---------------------------------------------------------------------------
# Bit-width rule prover (check-rules)
# ---------------------------------------------------------------------------

def prove_rules(timeout_ms: int) -> tuple[bool, str]:
    rules = [
        ("add_zero", lambda x, y, w: (x + bv_val(0, w), x)),
        ("sub_zero", lambda x, y, w: (x - bv_val(0, w), x)),
        ("sub_self", lambda x, y, w: (x - x, bv_val(0, w))),
        ("mul_zero", lambda x, y, w: (x * bv_val(0, w), bv_val(0, w))),
        ("mul_one", lambda x, y, w: (x * bv_val(1, w), x)),
        ("mul_two_shl", lambda x, y, w: (x * bv_val(2, w), x << bv_val(1, w))),
        ("and_zero", lambda x, y, w: (x & bv_val(0, w), bv_val(0, w))),
        ("and_allones", lambda x, y, w: (x & bv_val(-1, w), x)),
        ("and_self", lambda x, y, w: (x & x, x)),
        ("or_zero", lambda x, y, w: (x | bv_val(0, w), x)),
        ("or_allones", lambda x, y, w: (x | bv_val(-1, w), bv_val(-1, w))),
        ("or_self", lambda x, y, w: (x | x, x)),
        ("xor_zero", lambda x, y, w: (x ^ bv_val(0, w), x)),
        ("xor_self", lambda x, y, w: (x ^ x, bv_val(0, w))),
        ("add_comm", lambda x, y, w: (x + y, y + x)),
        ("mul_comm", lambda x, y, w: (x * y, y * x)),
        ("shl_zero", lambda x, y, w: (x << bv_val(0, w), x)),
        ("shr_u_zero", lambda x, y, w: (z3.LShR(x, bv_val(0, w)), x)),
        ("shr_s_zero", lambda x, y, w: (x >> bv_val(0, w), x)),
        ("rotl_zero", lambda x, y, w: (z3.RotateLeft(x, bv_val(0, w)), x)),
        ("zero_shl", lambda x, y, w: (bv_val(0, w) << (y & bv_val(w - 1, w)), bv_val(0, w))),
        ("zero_shr_u", lambda x, y, w: (z3.LShR(bv_val(0, w), y & bv_val(w - 1, w)), bv_val(0, w))),
        ("zero_shr_s", lambda x, y, w: (bv_val(0, w) >> (y & bv_val(w - 1, w)), bv_val(0, w))),
        ("zero_rotl", lambda x, y, w: (z3.RotateLeft(bv_val(0, w), y & bv_val(w - 1, w)), bv_val(0, w))),
        ("icmp_eq_self", lambda x, y, w: (x == x, z3.BoolVal(True))),
        ("icmp_ne_self", lambda x, y, w: (x != x, z3.BoolVal(False))),
        ("select_same", lambda x, y, w: (z3.If(z3.Extract(0, 0, x) == 1, y, y), y)),
    ]
    checked = 0
    for name, fn in rules:
        for w in ALL_INT_BITS:
            x = z3.BitVec("x", w)
            y = z3.BitVec("y", w)
            lhs, rhs = fn(x, y, w)
            s = z3.Solver()
            s.set("timeout", timeout_ms)
            s.add(lhs != rhs)
            r = s.check()
            if r != z3.unsat:
                return False, f"check-rules: FAIL {name} at i{w}: {r}"
            checked += 1

    # Width-restricted rules: mul by 2^k == shl k for w >= 2, and zext/trunc roundtrips for w >= 8
    for w in (8, 16, 32, 64, 128):
        x = z3.BitVec("x", w)
        for k in (1, 2, 3, w - 1):
            s = z3.Solver()
            s.set("timeout", timeout_ms)
            s.add((x * bv_val(1 << k, w)) != (x << bv_val(k, w)))
            if s.check() != z3.unsat:
                return False, f"check-rules: FAIL mul_pow2_shl at i{w} k={k}"
            checked += 1
        b = z3.BitVec("b", 1)
        for lhs, rhs, rn in (
            ((z3.ZeroExt(w - 1, b) != bv_val(0, w)), (b == bv_val(1, 1)), "icmp_ne_zext_i1_zero"),
            ((z3.ZeroExt(w - 1, b) == bv_val(0, w)), ((b ^ bv_val(1, 1)) == bv_val(1, 1)), "icmp_eq_zext_i1_zero"),
            (z3.Extract(0, 0, z3.ZeroExt(w - 1, b)), b, "trunc_zext_i1"),
            (z3.Extract(0, 0, z3.SignExt(w - 1, b)), b, "trunc_sext_i1"),
        ):
            s = z3.Solver()
            s.set("timeout", timeout_ms)
            s.add(lhs != rhs)
            if s.check() != z3.unsat:
                return False, f"check-rules: FAIL {rn} at i{w}"
            checked += 1

    # Division by a constant: what eval_div, div_pow2 and quot_by_high say, against division itself
    x8 = z3.BitVec("x8", 8)
    for signed in (False, True):
        for d in range(1, 128 if signed else 256):
            exact = x8 / bv_val(d, 8) if signed else z3.UDiv(x8, bv_val(d, 8))
            if d & (d - 1) == 0:
                forms = [div_pow2(signed, x8, d.bit_length() - 1)]
            else:
                highs = [(m, mul_high(signed, x8, bv_val(m, 8))) for m in range(256)]
                forms = [q for m, h in highs if (q := quot_by_high(signed, x8, d, m, h, 8)) is not None]
                if not forms and d < 128:
                    return False, f"check-rules: FAIL no multiplier for a division by {d}"
            for q in forms:
                s = z3.Solver()
                s.add(q != exact)
                if s.check() != z3.unsat:
                    return False, f"check-rules: FAIL division by {d}, signed {signed}"
                checked += 1
    for w, ks in ((16, range(15)), (32, (1, 2, 15, 30)), (64, (1, 3)), (128, (1,))):
        x = z3.BitVec("x", w)
        for k in ks:
            s = z3.Solver()
            s.set("timeout", timeout_ms)
            s.add(div_pow2(True, x, k) != x / bv_val(1 << k, w))
            if s.check() != z3.unsat:
                return False, f"check-rules: FAIL signed division by 2^{k} at i{w}"
            checked += 1
    for w in (8, 16, 32, 64, 128):  # the remainder from the quotient, and the bits themselves
        x = z3.BitVec("x", w)
        for signed in (False, True):
            for k in range(0, w - 1 if signed else w):
                s = z3.Solver()
                s.set("timeout", timeout_ms)
                s.add(rem_pow2(signed, x, k) != x - (div_pow2(signed, x, k) << bv_val(k, w)))
                if s.check() != z3.unsat:
                    return False, f"check-rules: FAIL remainder by 2^{k} at i{w}, signed {signed}"
                checked += 1

    # Negative sanity check: sdiv(x, 2) == ashr(x, 1) MUST be refuted at i8
    s_bad = z3.Solver()
    s_bad.add((x8 / bv_val(2, 8)) != (x8 >> bv_val(1, 8)))
    if s_bad.check() != z3.sat:
        return False, "check-rules: FAIL negative sanity check (sdiv/2 == ashr 1) was not refuted"
    return True, f"check-rules: ok ({checked} proofs across i1..i128, 1 false rule refuted)"


# ---------------------------------------------------------------------------
# Self-test: positive transforms (>= 8) and negative misoptimisations (>= 12)
# ---------------------------------------------------------------------------

def verify_texts(pair: tuple) -> tuple[bool, str]:
    return verify_modules(parse_gir(pair[0]), parse_gir(pair[1]), None, *pair[2:])


def run_selftest(timeout_ms: int) -> tuple[bool, str]:
    positives = [
        (
            "place_lines",
            """gir 1 ptrbits=64
file 0 "a.low"
func @f(%x: i64) -> (i64) {
  %c: i1 = icmp.eq %x, %x !0:3
  %r: i64 = if %c !0:3 {
    yield %x !0:4 @g
  } else {
    %z: i64 = const 0
    yield %z
  }
  return %r
}""",
            """gir 1 ptrbits=64
file 0 "a.low"
func @f(%x: i64) -> (i64) {
  !0:3
  %c: i1 = icmp.eq %x, %x
  %r: i64 = if %c {
    !0:4 @g
    yield %x
  } else {
    !-
    %z: i64 = const 0
    yield %z
  }
  return %r
}""",
        ),
        (
            "const_fold",
            """gir 1 ptrbits=64
func @f(%x: i64) -> (i64) {
  %a: i64 = const 7
  %b: i64 = const 11
  %c: i64 = mul %a, %b
  %d: i64 = add %x, %c
  return %d
}""",
            """gir 1 ptrbits=64
func @f(%x: i64) -> (i64) {
  %c: i64 = const 77
  %d: i64 = add %x, %c
  return %d
}""",
        ),
        (
            "alg_identity",
            """gir 1 ptrbits=64
func @f(%x: i64) -> (i64) {
  %z: i64 = const 0
  %one: i64 = const 1
  %a: i64 = add %x, %z
  %b: i64 = mul %a, %one
  %c: i64 = xor %x, %x
  %d: i64 = add %b, %c
  return %d
}""",
            """gir 1 ptrbits=64
func @f(%x: i64) -> (i64) {
  return %x
}""",
        ),
        (
            "i128_fold",
            """gir 1 ptrbits=64
func @f(%x: i128) -> (i128) {
  %a: i128 = const 10
  %b: i128 = const 5
  %c: i128 = add %a, %b
  %d: i128 = add %x, %c
  return %d
}""",
            """gir 1 ptrbits=64
func @f(%x: i128) -> (i128) {
  %c: i128 = const 15
  %d: i128 = add %x, %c
  return %d
}""",
        ),
        (
            "dead_pure_dce",
            """gir 1 ptrbits=64
func @f(%x: i64, %y: i64) -> (i64) {
  %d1: i64 = mul %x, %y
  %d2: i64 = add %d1, %x
  return %x
}""",
            """gir 1 ptrbits=64
func @f(%x: i64, %y: i64) -> (i64) {
  return %x
}""",
        ),
        (
            "gvn_cse",
            """gir 1 ptrbits=64
func @f(%x: i64, %y: i64) -> (i64) {
  %a: i64 = add %x, %y
  %b: i64 = add %x, %y
  %c: i64 = xor %a, %b
  return %c
}""",
            """gir 1 ptrbits=64
func @f(%x: i64, %y: i64) -> (i64) {
  %z: i64 = const 0
  return %z
}""",
        ),
        (
            "mem2reg_slot_promote",
            """gir 1 ptrbits=64
func @f(%x: i64, $s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8
  $s2 = store %p, %x, $s1 align=8
  %v: i64, $s3 = load %p, $s2 align=8
  return %v, $s3
}""",
            """gir 1 ptrbits=64
func @f(%x: i64, $s) -> (i64, st) {
  return %x, $s
}""",
        ),
        (
            "zfill_elim_valid",
            """gir 1 ptrbits=64
func @f(%x: i64, $s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8
  $s2 = store %p, %x, $s1 align=8
  %v: i64, $s3 = load %p, $s2 align=8
  return %v, $s3
}""",
            """gir 1 ptrbits=64
func @f(%x: i64, $s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8 zfill=0
  $s2 = store %p, %x, $s1 align=8
  %v: i64, $s3 = load %p, $s2 align=8
  return %v, $s3
}""",
        ),
        (
            "dead_local_store",
            """gir 1 ptrbits=64
func @f(%x: i64, %y: i64, $s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8
  $s2 = store %p, %x, $s1 align=8
  $s3 = store %p, %y, $s2 align=8
  %v: i64, $s4 = load %p, $s3 align=8
  return %v, $s4
}""",
            """gir 1 ptrbits=64
func @f(%x: i64, %y: i64, $s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8
  $s2 = store %p, %y, $s1 align=8
  %v: i64, $s3 = load %p, $s2 align=8
  return %v, $s3
}""",
        ),
        (
            "licm_pure_valid",
            """gir 1 ptrbits=64
func @f(%n: i64, %a: i64, %b: i64) -> (i64) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64 = loop (%i: i64 = %z, %acc: i64 = %z) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %acc
    } else {
      yield
    }
    %inv: i64 = add %a, %b
    %acc2: i64 = add %acc, %inv
    %i2: i64 = add %i, %one
    next %i2, %acc2
  }
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%n: i64, %a: i64, %b: i64) -> (i64) {
  %z: i64 = const 0
  %one: i64 = const 1
  %inv: i64 = add %a, %b
  %r: i64 = loop (%i: i64 = %z, %acc: i64 = %z) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %acc
    } else {
      yield
    }
    %acc2: i64 = add %acc, %inv
    %i2: i64 = add %i, %one
    next %i2, %acc2
  }
  return %r
}""",
        ),
        (
            "fill_loop",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %three: i64 = const 3
  %v: i64 = const -1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    $g = block {
      %c: i1 = icmp.ult %i, %n
      if %c {
        %d: i64 = shl %i, %three
        %q: ptr = ptradd %p, %d
        $m = store %q, %v, $l align=8
        exit 1, $m
      } else {
        yield
      }
      exit 1, %i, $l
    }
    %j: i64 = add %i, %one
    next %j, $g
  }
  return %r, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %three: i64 = const 3
  %b: i8 = const 255
  %k: i64 = shl %n, %three
  $e = memset %p, %b, %k, $s
  return %n, $e
}""",
        ),
        (
            "licm_beside_store",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    %w: i64 = mul %n, %n
    $m = store %p, %w, $l align=8
    next %j, $m
  }
  %t: i64 = add %r, %one
  return %t, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %w: i64 = mul %n, %n
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    $m = store %p, %w, $l align=8
    next %j, $m
  }
  %t: i64 = add %r, %one
  return %t, $e
}""",
        ),
        (
            "call_copied",
            """gir 1 ptrbits=64
trap 1 "neg" exit=1
func @g(%x: i64, %y: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %y, %z
  $s2 = if %e {
    return %x, $s1
  } else {
    yield $s1
  }
  %d: i64 = sub %x, %y
  return %d, $s2
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %r: i64, $s1 = call @g(%a, %b, $s)
  return %r, $s1
}""",
            """gir 1 ptrbits=64
trap 1 "neg" exit=1
func @g(%x: i64, %y: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %y, %z
  $s2 = if %e {
    return %x, $s1
  } else {
    yield $s1
  }
  %d: i64 = sub %x, %y
  return %d, $s2
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %a, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %b, %z
  %r: i64, $s3 = block {
    $s2 = if %e {
      exit 1, %a, $s1
    } else {
      yield $s1
    }
    %d: i64 = sub %a, %b
    yield %d, $s2
  }
  return %r, $s3
}""",
        ),
        (
            "lanes_swap_and_mask",
            """gir 1 ptrbits=64
func @f(%a: v4xi32, %b: v4xi32) -> (v4xi32) {
  %s: v4xi32 = add %a, %b
  %m: v4xi32 = vicmp.slt %a, %b
  %r: v4xi32 = vsel %m, %s, %a
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%a: v4xi32, %b: v4xi32) -> (v4xi32) {
  %s: v4xi32 = add %b, %a
  %m: v4xi32 = vicmp.sge %a, %b
  %r: v4xi32 = vsel %m, %a, %s
  return %r
}""",
        ),
        (
            "lanes_one_by_one",
            """gir 1 ptrbits=64
func @f(%a: v2xf64, %b: v2xf64) -> (v2xf64) {
  %r: v2xf64 = fadd %a, %b
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%a: v2xf64, %b: v2xf64) -> (v2xf64) {
  %a0: f64 = extract %a lane=0
  %a1: f64 = extract %a lane=1
  %b0: f64 = extract %b lane=0
  %b1: f64 = extract %b lane=1
  %s0: f64 = fadd %a0, %b0
  %s1: f64 = fadd %a1, %b1
  %t: v2xf64 = splat %s0
  %r: v2xf64 = insert %t, %s1 lane=1
  return %r
}""",
        ),
        (
            "lanes_load_after_store",
            """gir 1 ptrbits=64
func @f(%p: ptr, %a: v4xi32, $s) -> (v4xi32, st) {
  $t = store %p, %a, $s align=4
  %r: v4xi32, $u = load %p, $t align=4
  return %r, $u
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %a: v4xi32, $s) -> (v4xi32, st) {
  $t = store %p, %a, $s align=4
  return %a, $t
}""",
        ),
    ]

    negatives = [
        (
            "bad_lanes_carry",
            """gir 1 ptrbits=64
func @f(%a: v4xi32, %b: v4xi32) -> (v4xi32) {
  %r: v4xi32 = add %a, %b
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%a: v4xi32, %b: v4xi32) -> (v4xi32) {
  %x: i128 = bitcast %a
  %y: i128 = bitcast %b
  %z: i128 = add %x, %y
  %r: v4xi32 = bitcast %z
  return %r
}""",
        ),
        (
            "bad_lanes_unsigned",
            """gir 1 ptrbits=64
func @f(%a: v4xi32, %b: v4xi32) -> (v4xi32) {
  %r: v4xi32 = vicmp.slt %a, %b
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%a: v4xi32, %b: v4xi32) -> (v4xi32) {
  %r: v4xi32 = vicmp.ult %a, %b
  return %r
}""",
        ),
        (
            "bad_lanes_order",
            """gir 1 ptrbits=64
func @f(%a: v4xi32) -> (i32) {
  %r: i32 = extract %a lane=1
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%a: v4xi32) -> (i32) {
  %r: i32 = extract %a lane=2
  return %r
}""",
        ),
        (
            "bad_lanes_vsel_arms",
            """gir 1 ptrbits=64
func @f(%m: v4xi32, %a: v4xi32, %b: v4xi32) -> (v4xi32) {
  %r: v4xi32 = vsel %m, %a, %b
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%m: v4xi32, %a: v4xi32, %b: v4xi32) -> (v4xi32) {
  %r: v4xi32 = vsel %m, %b, %a
  return %r
}""",
        ),
        (
            "bad_lanes_shuffle_wraps",
            """gir 1 ptrbits=64
func @f(%a: v16xi8, %i: v16xi8) -> (v16xi8) {
  %r: v16xi8 = shuffle %a, %i
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%a: v16xi8, %i: v16xi8) -> (v16xi8) {
  %c: i8 = const 15
  %k: v16xi8 = splat %c
  %j: v16xi8 = and %i, %k
  %r: v16xi8 = shuffle %a, %j
  return %r
}""",
        ),
        (
            "bad_lanes_half_stored",
            """gir 1 ptrbits=64
func @f(%p: ptr, %a: v2xi64, %x: i64, $s) -> (v2xi64, st) {
  $t = store %p, %a, $s align=8
  %e: i64 = const 8
  %q: ptr = ptradd %p, %e
  $u = store %q, %x, $t align=8
  %r: v2xi64, $v = load %p, $u align=8
  return %r, $v
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %a: v2xi64, %x: i64, $s) -> (v2xi64, st) {
  $t = store %p, %a, $s align=8
  %e: i64 = const 8
  %q: ptr = ptradd %p, %e
  $u = store %q, %x, $t align=8
  return %a, $u
}""",
        ),
        (
            "bad_i8_trunc",
            """gir 1 ptrbits=64
func @f(%x: i8) -> (i64) {
  %c: i8 = const 1
  %a: i8 = add %x, %c
  %r: i64 = zext %a
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%x: i8) -> (i64) {
  %e: i64 = zext %x
  %c: i64 = const 1
  %r: i64 = add %e, %c
  return %r
}""",
        ),
        (
            "bad_shr_sign",
            """gir 1 ptrbits=64
func @f(%x: i64) -> (i64) {
  %c: i64 = const 1
  %r: i64 = shr.s %x, %c
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%x: i64) -> (i64) {
  %c: i64 = const 1
  %r: i64 = shr.u %x, %c
  return %r
}""",
        ),
        (
            "bad_trap_order_swap",
            """gir 1 ptrbits=64
trap 1 "a" exit=1
trap 2 "b" exit=2
func @f(%c1: i1, %c2: i1, $s) -> (st) {
  $s1 = trapif %c1, 1, $s
  $s2 = trapif %c2, 2, $s1
  return $s2
}""",
            """gir 1 ptrbits=64
trap 1 "a" exit=1
trap 2 "b" exit=2
func @f(%c1: i1, %c2: i1, $s) -> (st) {
  $s1 = trapif %c2, 2, $s
  $s2 = trapif %c1, 1, $s1
  return $s2
}""",
        ),
        (
            "bad_div_trap_dropped",
            """gir 1 ptrbits=64
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %r: i64, $s1 = div.s %a, %b, $s
  return %r, $s1
}""",
            """gir 1 ptrbits=64
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %r: i64 = div.s.nt %a, %b
  return %r, $s
}""",
        ),
        (
            "bad_zfill_elim_unread_zero",
            """gir 1 ptrbits=64
func @f($s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8
  %v: i64, $s2 = load %p, $s1 align=8
  return %v, $s2
}""",
            """gir 1 ptrbits=64
func @f($s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8 zfill=0
  %v: i64, $s2 = load %p, $s1 align=8
  return %v, $s2
}""",
        ),
        (
            "bad_drop_caller_store",
            """gir 1 ptrbits=64
func @f(%p: ptr, %v: i64, $s) -> (st) {
  $s1 = store %p, %v, $s align=8
  return $s1
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %v: i64, $s) -> (st) {
  return $s
}""",
        ),
        (
            "bad_delete_infinite_loop",
            """gir 1 ptrbits=64
func @f(%n: i64) -> (i64) {
  %z: i64 = const 0
  %r: i64 = loop (%i: i64 = %z) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %z
    } else {
      yield
    }
    next %i
  }
  return %r
}""",
            """gir 1 ptrbits=64
func @f(%n: i64) -> (i64) {
  %z: i64 = const 0
  return %z
}""",
        ),
        (
            "bad_hoist_trap_from_if",
            """gir 1 ptrbits=64
trap 1 "boom" exit=1
func @f(%c: i1, $s) -> (st) {
  if %c {
    $s1 = trapif %c, 1, $s
    yield
  } else {
    yield
  }
  return $s
}""",
            """gir 1 ptrbits=64
trap 1 "boom" exit=1
func @f(%c: i1, $s) -> (st) {
  %t: i1 = const 1
  $s1 = trapif %t, 1, $s
  return $s1
}""",
        ),
        (
            "bad_hoist_div_from_loop",
            """gir 1 ptrbits=64
func @f(%n: i64, %a: i64, %b: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64, $sr = loop (%i: i64 = %z, %acc: i64 = %z, $sl = $s) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %acc, $sl
    } else {
      yield
    }
    %q: i64, $s1 = div.s %a, %b, $sl
    %acc2: i64 = add %acc, %q
    %i2: i64 = add %i, %one
    next %i2, %acc2, $s1
  }
  return %r, $sr
}""",
            """gir 1 ptrbits=64
func @f(%n: i64, %a: i64, %b: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %q: i64, $s0 = div.s %a, %b, $s
  %r: i64, $sr = loop (%i: i64 = %z, %acc: i64 = %z, $sl = $s0) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %acc, $sl
    } else {
      yield
    }
    %acc2: i64 = add %acc, %q
    %i2: i64 = add %i, %one
    next %i2, %acc2, $sl
  }
  return %r, $sr
}""",
        ),
        (
            "bad_fill_length",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %three: i64 = const 3
  %v: i64 = const -1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    $g = block {
      %c: i1 = icmp.ult %i, %n
      if %c {
        %d: i64 = shl %i, %three
        %q: ptr = ptradd %p, %d
        $m = store %q, %v, $l align=8
        exit 1, $m
      } else {
        yield
      }
      exit 1, %i, $l
    }
    %j: i64 = add %i, %one
    next %j, $g
  }
  return %r, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %three: i64 = const 2
  %b: i8 = const 255
  %k: i64 = shl %n, %three
  $e = memset %p, %b, %k, $s
  return %n, $e
}""",
        ),
        (
            "bad_fill_byte",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %three: i64 = const 3
  %v: i64 = const -1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    $g = block {
      %c: i1 = icmp.ult %i, %n
      if %c {
        %d: i64 = shl %i, %three
        %q: ptr = ptradd %p, %d
        $m = store %q, %v, $l align=8
        exit 1, $m
      } else {
        yield
      }
      exit 1, %i, $l
    }
    %j: i64 = add %i, %one
    next %j, $g
  }
  return %r, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %three: i64 = const 3
  %b: i8 = const 254
  %k: i64 = shl %n, %three
  $e = memset %p, %b, %k, $s
  return %n, $e
}""",
        ),
        (
            "bad_fill_result",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %three: i64 = const 3
  %v: i64 = const -1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    $g = block {
      %c: i1 = icmp.ult %i, %n
      if %c {
        %d: i64 = shl %i, %three
        %q: ptr = ptradd %p, %d
        $m = store %q, %v, $l align=8
        exit 1, $m
      } else {
        yield
      }
      exit 1, %i, $l
    }
    %j: i64 = add %i, %one
    next %j, $g
  }
  return %r, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %three: i64 = const 3
  %b: i8 = const 255
  %k: i64 = shl %n, %three
  $e = memset %p, %b, %k, $s
  return %k, $e
}""",
        ),
        (
            "bad_fill_one_more",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %three: i64 = const 3
  %v: i64 = const -1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    $g = block {
      %c: i1 = icmp.ule %i, %n
      if %c {
        %d: i64 = shl %i, %three
        %q: ptr = ptradd %p, %d
        $m = store %q, %v, $l align=8
        exit 1, $m
      } else {
        yield
      }
      exit 1, %i, $l
    }
    %j: i64 = add %i, %one
    next %j, $g
  }
  return %r, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %three: i64 = const 3
  %b: i8 = const 255
  %k: i64 = shl %n, %three
  $e = memset %p, %b, %k, $s
  return %n, $e
}""",
        ),
        (
            "bad_fill_two_bytes",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %three: i64 = const 3
  %v: i64 = const 0xff00ff00ff00ff
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    $g = block {
      %c: i1 = icmp.ult %i, %n
      if %c {
        %d: i64 = shl %i, %three
        %q: ptr = ptradd %p, %d
        $m = store %q, %v, $l align=8
        exit 1, $m
      } else {
        yield
      }
      exit 1, %i, $l
    }
    %j: i64 = add %i, %one
    next %j, $g
  }
  return %r, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %three: i64 = const 3
  %b: i8 = const 255
  %k: i64 = shl %n, %three
  $e = memset %p, %b, %k, $s
  return %n, $e
}""",
        ),
        (
            "bad_loop_store",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1

  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    $m = store %p, %i, $l align=8
    next %j, $m
  }
  %t: i64 = add %r, %one
  return %t, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1

  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    $m = store %p, %j, $l align=8
    next %j, $m
  }
  %t: i64 = add %r, %one
  return %t, $e
}""",
        ),
        (
            "bad_store_before_loop",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1

  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    $m = store %p, %i, $l align=8
    next %j, $m
  }
  %t: i64 = add %r, %one
  return %t, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  $a = store %p, %n, $s align=8
  %r: i64, $e = loop (%i: i64 = %z, $l = $a) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    $m = store %p, %i, $l align=8
    next %j, $m
  }
  %t: i64 = add %r, %one
  return %t, $e
}""",
        ),
        (
            "bad_after_loop",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1

  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    $m = store %p, %i, $l align=8
    next %j, $m
  }
  %t: i64 = add %r, %one
  return %t, $e
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1

  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    $m = store %p, %i, $l align=8
    next %j, $m
  }
  %t: i64 = add %r, %r
  return %t, $e
}""",
        ),
        (
            "bad_call_in_loop_gone",
            """gir 1 ptrbits=64
extern @g(i64, st) -> (st)
extern @g2(i64, i64, st) -> (st)
func @f(%n: i64, $s) -> (st) {
  %z: i64 = const 0
  %one: i64 = const 1
  $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    $m = call @g(%i, $l)
    next %j, $m
  }
  return $e
}""",
            """gir 1 ptrbits=64
extern @g(i64, st) -> (st)
extern @g2(i64, i64, st) -> (st)
func @f(%n: i64, $s) -> (st) {
  %z: i64 = const 0
  %one: i64 = const 1
  $e = loop (%i: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %i, %n
    if %d {
      exit 1, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    next %j, $l
  }
  return $e
}""",
        ),
        (
            "bad_load_kept_past_call",
            """gir 1 ptrbits=64
extern @g(i64, st) -> (st)
extern @g2(i64, i64, st) -> (st)
func @f(%p: ptr, %x: i64, $s) -> (i64, st) {
  $a = store %p, %x, $s align=8
  $b = call @g(%x, $a)
  %v: i64, $c = load %p, $b align=8
  return %v, $c
}""",
            """gir 1 ptrbits=64
extern @g(i64, st) -> (st)
extern @g2(i64, i64, st) -> (st)
func @f(%p: ptr, %x: i64, $s) -> (i64, st) {
  $a = store %p, %x, $s align=8
  $b = call @g(%x, $a)
  return %x, $b
}""",
        ),
        (
            "bad_store_moved_past_call",
            """gir 1 ptrbits=64
extern @g(i64, st) -> (st)
extern @g2(i64, i64, st) -> (st)
func @f(%p: ptr, %x: i64, $s) -> (st) {
  $a = store %p, %x, $s align=8
  $b = call @g(%x, $a)
  return $b
}""",
            """gir 1 ptrbits=64
extern @g(i64, st) -> (st)
extern @g2(i64, i64, st) -> (st)
func @f(%p: ptr, %x: i64, $s) -> (st) {
  $b = call @g(%x, $s)
  $a = store %p, %x, $b align=8
  return $a
}""",
        ),
        (
            "bad_volatile_value",
            """gir 1 ptrbits=64
func @f(%p: ptr, %x: i64, %y: i64, $s) -> (st) {
  $a = store %p, %x, $s align=8 volatile
  $b = store %p, %y, $a align=8 volatile
  return $b
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %x: i64, %y: i64, $s) -> (st) {
  $a = store %p, %y, $s align=8 volatile
  $b = store %p, %y, $a align=8 volatile
  return $b
}""",
        ),
        (
            "bad_memcpy_source",
            """gir 1 ptrbits=64
func @f(%p: ptr, %q: ptr, %n: i64, $s) -> (st) {
  $a = memcpy %p, %q, %n, $s align=1
  return $a
}""",
            """gir 1 ptrbits=64
func @f(%p: ptr, %q: ptr, %n: i64, $s) -> (st) {
  $a = memcpy %p, %p, %n, $s align=1
  return $a
}""",
        ),
        (
            "bad_call_in_one_arm",
            """gir 1 ptrbits=64
extern @g(i64, st) -> (st)
extern @g2(i64, i64, st) -> (st)
func @f(%c: i1, %x: i64, $s) -> (st) {
  $r = if %c {
    $a = call @g(%x, $s)
    yield $a
  } else {
    $b = call @g2(%x, %x, $s)
    yield $b
  }
  return $r
}""",
            """gir 1 ptrbits=64
extern @g(i64, st) -> (st)
extern @g2(i64, i64, st) -> (st)
func @f(%c: i1, %x: i64, $s) -> (st) {
  %z: i64 = const 0
  $r = if %c {
    $a = call @g(%x, $s)
    yield $a
  } else {
    $b = call @g2(%x, %z, $s)
    yield $b
  }
  return $r
}""",
        ),
        (
            "bad_store_past_trapif",
            """gir 1 ptrbits=64
trap 1 "fail" exit=1
func @f(%p: ptr, %v: i64, %c: i1, $s) -> (st) {
  $s1 = trapif %c, 1, $s
  $s2 = store %p, %v, $s1 align=8
  return $s2
}""",
            """gir 1 ptrbits=64
trap 1 "fail" exit=1
func @f(%p: ptr, %v: i64, %c: i1, $s) -> (st) {
  $s1 = store %p, %v, $s align=8
  $s2 = trapif %c, 1, $s1
  return $s2
}""",
        ),
        (
            "call_copied_args_swapped",
            """gir 1 ptrbits=64
trap 1 "neg" exit=1
func @g(%x: i64, %y: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %y, %z
  $s2 = if %e {
    return %x, $s1
  } else {
    yield $s1
  }
  %d: i64 = sub %x, %y
  return %d, $s2
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %r: i64, $s1 = call @g(%a, %b, $s)
  return %r, $s1
}""",
            """gir 1 ptrbits=64
trap 1 "neg" exit=1
func @g(%x: i64, %y: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %y, %z
  $s2 = if %e {
    return %x, $s1
  } else {
    yield $s1
  }
  %d: i64 = sub %x, %y
  return %d, $s2
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %b, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %a, %z
  %r: i64, $s3 = block {
    $s2 = if %e {
      exit 1, %b, $s1
    } else {
      yield $s1
    }
    %d: i64 = sub %b, %a
    yield %d, $s2
  }
  return %r, $s3
}""",
        ),
        (
            "call_copied_trap_lost",
            """gir 1 ptrbits=64
trap 1 "neg" exit=1
func @g(%x: i64, %y: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %y, %z
  $s2 = if %e {
    return %x, $s1
  } else {
    yield $s1
  }
  %d: i64 = sub %x, %y
  return %d, $s2
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %r: i64, $s1 = call @g(%a, %b, $s)
  return %r, $s1
}""",
            """gir 1 ptrbits=64
trap 1 "neg" exit=1
func @g(%x: i64, %y: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %y, %z
  $s2 = if %e {
    return %x, $s1
  } else {
    yield $s1
  }
  %d: i64 = sub %x, %y
  return %d, $s2
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %a, %z
  %e: i1 = icmp.eq %b, %z
  %r: i64, $s3 = block {
    $s2 = if %e {
      exit 1, %a, $s
    } else {
      yield $s
    }
    %d: i64 = sub %a, %b
    yield %d, $s2
  }
  return %r, $s3
}""",
        ),
        (
            "call_copied_early_return_wrong",
            """gir 1 ptrbits=64
trap 1 "neg" exit=1
func @g(%x: i64, %y: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %y, %z
  $s2 = if %e {
    return %x, $s1
  } else {
    yield $s1
  }
  %d: i64 = sub %x, %y
  return %d, $s2
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %r: i64, $s1 = call @g(%a, %b, $s)
  return %r, $s1
}""",
            """gir 1 ptrbits=64
trap 1 "neg" exit=1
func @g(%x: i64, %y: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %y, %z
  $s2 = if %e {
    return %x, $s1
  } else {
    yield $s1
  }
  %d: i64 = sub %x, %y
  return %d, $s2
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %a, %z
  $s1 = trapif %n, $s code=1
  %e: i1 = icmp.eq %b, %z
  %r: i64, $s3 = block {
    $s2 = if %e {
      exit 1, %b, $s1
    } else {
      yield $s1
    }
    %d: i64 = sub %a, %b
    yield %d, $s2
  }
  return %r, $s3
}""",
        ),
    ]

    # the same rewrite, right when the classes are stated disjoint and wrong when they are not
    disjoint_case = ("""gir 1 ptrbits=64
disjoint 1 2 cert=5
func @f(%p: ptr, %q: ptr, %x: i32, $s) -> (i32, st) {
  %a: i32, $1 = load %p, $s align=4 class=1
  $2 = store %q, %x, $1 align=4 class=CC
  %b: i32, $3 = load %p, $2 align=4 class=1
  %c: i32 = add %a, %b
  return %c, $3
}""", """gir 1 ptrbits=64
disjoint 1 2 cert=5
func @f(%p: ptr, %q: ptr, %x: i32, $s) -> (i32, st) {
  %a: i32, $1 = load %p, $s align=4 class=1
  $2 = store %q, %x, $1 align=4 class=CC
  %c: i32 = add %a, %a
  return %c, $2
}""")
    rec = """gir 1 ptrbits=64
func @f(%x: i64, $s) -> (i64, st) {
  %one: i64 = const 1
  %d: i1 = icmp.ule %x, %one
  if %d {
    return %x, $s
  } else {
    yield
  }
  %a: i64 = sub %x, %one
  %u: i64, $t = call @f(%a, $s)
  %r: i64 = add %u, %x
  return %r, $t
}"""
    rec_in = """gir 1 ptrbits=64
func @f(%x: i64, $s) -> (i64, st) {
  %one: i64 = const 1
  %d: i1 = icmp.ule %x, %one
  if %d {
    return %x, $s
  } else {
    yield
  }
  %a: i64 = sub %x, %one
  %u: i64, $t = block {
    %e: i1 = icmp.ule %a, %one
    if %e {
      exit 1, %a, $s
    } else {
      yield
    }
    %b: i64 = sub %a, %one
    %v: i64, $v = call @f(%b, $s)
    %v2: i64, $w = call @f(%b, $v)
    %q: i64 = add %v, %a
    yield %q, $w
  }
  %r: i64 = add %u, %x
  return %r, $t
}"""
    rec2 = rec.replace("  %r: i64 = add %u, %x\n  return %r, $t", "  %u2: i64, $u = call @f(%a, $t)\n  %r: i64 = add %u, %u2\n  return %r, $u")
    rec2_in = rec_in.replace("  %r: i64 = add %u, %x\n  return %r, $t", "  %u2: i64, $u = call @f(%a, $t)\n  %r: i64 = add %u, %u2\n  return %r, $u")
    rec2_in = rec2_in.replace("add %v, %a", "add %v, %v2")
    half = rec2_in  # the first call followed, the second left: neither all of one level nor none
    whole = rec2_in.replace("  %u2: i64, $u = call @f(%a, $t)\n", """  %u2: i64, $u = block {
    %e2: i1 = icmp.ule %a, %one
    if %e2 {
      exit 1, %a, $t
    } else {
      yield
    }
    %b2: i64 = sub %a, %one
    %w1: i64, $w1 = call @f(%b2, $t)
    %w2: i64, $w2 = call @f(%b2, $w1)
    %q2: i64 = add %w1, %w2
    yield %q2, $w2
  }
""")
    positives.append(("a function copied into itself", rec2, whole))
    negatives.append(("a function copied into itself in part", rec2, half))
    negatives.append(("a function copied into itself, a call more", rec, rec_in))
    negatives.append(("a function copied into itself with another argument", rec2, whole.replace("sub %a, %one\n    %w1", "sub %x, %one\n    %w1")))
    negatives.append(("a function copied into itself, one result of its end", rec2, whole.replace("exit 1, %a, $t", "exit 1, %x, $t")))
    positives.append(("a store of a disjoint class", *[t.replace("CC", "2") for t in disjoint_case]))
    negatives.append(("a store of a class nothing is said of", *[t.replace("CC", "3") for t in disjoint_case]))
    negatives.append(("a claim only the output makes", disjoint_case[0].replace("disjoint 1 2 cert=5\n", "").replace("CC", "2"), disjoint_case[1].replace("CC", "2")))

    fact_case = """gir 1 ptrbits=64
trap 1 "range" exit=1
func @f(%x: i32, $s) -> (i32, st) {
  %k: i32 = const KK
  fact %x lo=-3 hi=9 cert=4
  %c: i1 = icmp.sgt %x, %k
  $1 = trapif %c, $s code=1
  return %x, $1
}"""
    fact_gone = fact_case.replace("  $1 = trapif %c, $s code=1\n", "").replace("%x, $1", "%x, $s")
    positives.append(("a check a fact makes needless", *[t.replace("KK", "9") for t in (fact_case, fact_gone)]))
    negatives.append(("a check a fact does not cover", *[t.replace("KK", "8") for t in (fact_case, fact_gone)]))
    no_fact = fact_case.replace("  fact %x lo=-3 hi=9 cert=4\n", "")
    negatives.append(("a fact only the output states", *[t.replace("KK", "9") for t in (no_fact, fact_gone)]))

    through = """gir 1 ptrbits=64
extern @a(i32, st) -> (i32, st)
extern @b(i32, st) -> (i32, st)
func @f(%x: i32, $s) -> (i32, st) {
  %p: ptr = symaddr @a
  %q: ptr = symaddr @b
  %r: i32, $1 = calli %p(%x, $s)
  return %r, $1
}"""
    positives.append(("a call through another name of the same pointer", through, through.replace("%p", "%z")))
    negatives.append(("a call through another pointer of the same name", through, through.replace("@a\n  %q", "@b\n  %q")))

    sw = """gir 1 ptrbits=64
func @f(%x: i8, %y: i32) -> (i32) {
  %r: i32 = switch %x {
    case 1 {
      %a: i32 = add %y, %y
      yield %a
    }
    case 200 {
      yield %y
    }
    default {
      %z: i32 = const 0
      yield %z
    }
  }
  return %r
}"""
    ifs = """gir 1 ptrbits=64
func @f(%x: i8, %y: i32) -> (i32) {
  %k: i8 = const -56
  %one: i8 = const 1
  %z: i32 = const 0
  %a: i32 = add %y, %y
  %c: i1 = icmp.eq %x, %k
  %d: i1 = icmp.eq %x, %one
  %s: i32 = select %c, %y, %z
  %r: i32 = select %d, %a, %s
  return %r
}"""
    positives.append(("a switch as selects", sw, ifs))
    negatives.append(("a switch with a case off by one", sw, ifs.replace("const -56", "const -55")))

    flt = """gir 1 ptrbits=64
func @f(%x: f64, %y: f64, $s) -> (i32, f64, st) {
  %k: f64 = const 0x1.8p+0
  %a: f64 = fadd %x, %k
  %n: f64 = fneg %a
  %m: f64 = fneg %n
  %b: f64 = fmul %m, %y
  %i: i32, $1 = fcvt.s %b, $s
  return %i, %b, $1
}"""
    flt_short = flt.replace("  %n: f64 = fneg %a\n  %m: f64 = fneg %n\n", "").replace("fmul %m", "fmul %a")
    positives.append(("two float negations gone", flt, flt_short))
    negatives.append(("float operands of an addition taken from another", flt, flt_short.replace("fadd %x", "fadd %y")))
    negatives.append(("a float constant off by the last bit", flt, flt_short.replace("0x1.8p+0", "0x1.8000000000001p+0")))
    negatives.append(("a float conversion that no longer traps", flt, flt_short.replace("%i: i32, $1 = fcvt.s %b, $s", "%i: i32 = fcvt.s.nt %b").replace("%b, $1", "%b, $s")))

    atom = """gir 1 ptrbits=64
func @f(%p: ptr, $s) -> (i64, st) {
  %one: i64 = const 1
  %a: i64, $1 = aload.acquire %p, $s
  %b: i64, $2 = armw.add.seq_cst %p, %one, $1
  %r: i64 = add %a, %b
  return %r, $2
}"""
    positives.append(("atomics left as they are", atom, atom.replace("add %a, %b", "add %b, %a")))
    negatives.append(("an atomic of a weaker order", atom, atom.replace("armw.add.seq_cst", "armw.add.relaxed")))
    negatives.append(("an atomic load gone", atom, atom.replace("  %a: i64, $1 = aload.acquire %p, $s\n", "").replace("%one, $1", "%one, $s").replace("add %a, %b", "add %b, %b")))

    ovf = """gir 1 ptrbits=64
func @f(%x: i16, %y: i16) -> (i16, i1) {
  %a: i16, %o: i1 = OP %x, %y
  return %a, %o
}"""
    add_u = """gir 1 ptrbits=64
func @f(%x: i16, %y: i16) -> (i16, i1) {
  %a: i16 = add %x, %y
  %o: i1 = icmp.PRED %a, %x
  return %a, %o
}"""
    positives.append(("an unsigned overflow as a comparison", ovf.replace("OP", "addo.u"), add_u.replace("PRED", "ult")))
    negatives.append(("a signed overflow as that comparison", ovf.replace("OP", "addo.s"), add_u.replace("PRED", "ult")))
    negatives.append(("that comparison taking an equal sum", ovf.replace("OP", "addo.u"), add_u.replace("PRED", "ule")))

    div7 = """gir 1 ptrbits=64
func @f(%x: i64, $s) -> (i64, i64, st) {
  %d: i64 = const 7
  %q: i64, $1 = div.u %x, %d, $s
  %r: i64, $2 = rem.u %x, %d, $1
  return %q, %r, $2
}"""
    mul7 = """gir 1 ptrbits=64
func @f(%x: i64, $s) -> (i64, i64, st) {
  %m: i64 = const 0x2492492492492493
  %one: i64 = const 1
  %two: i64 = const 2
  %d: i64 = const 7
  %t: i64 = mulhi.u %x, %m
  %a: i64 = sub %x, %t
  %b: i64 = shr.u %a, %one
  %c: i64 = add %b, %t
  %q: i64 = shr.u %c, %two
  %p: i64 = mul %q, %d
  %r: i64 = sub %x, %p
  return %q, %r, $s
}"""
    positives.append(("a 64-bit division by 7 as a multiplication", div7, mul7))
    negatives.append(("that multiplier one too small", div7, mul7.replace("492493", "492492")))
    negatives.append(("one shift too many", div7, mul7.replace("%two: i64 = const 2", "%two: i64 = const 3")))
    sdiv = """gir 1 ptrbits=64
func @f(%x: i32, $s) -> (i32, st) {
  %d: i32 = const -10
  %q: i32, $1 = div.s %x, %d, $s
  return %q, $1
}"""
    smul = """gir 1 ptrbits=64
func @f(%x: i32, $s) -> (i32, st) {
  %m: i32 = const 0x66666667
  %two: i32 = const 2
  %w: i32 = const 31
  %z: i32 = const 0
  %h: i32 = mulhi.s %x, %m
  %a: i32 = shr.s %h, %two
  %n: i32 = shr.u %x, %w
  %b: i32 = add %a, %n
  %q: i32 = sub %z, %b
  return %q, $s
}"""
    positives.append(("a signed division by -10", sdiv, smul))
    negatives.append(("a signed division that rounds down", sdiv, smul.replace("add %a, %n", "add %a, %z")))

    # Loops that carry other values than before: slots that became parameters
    slots = """gir 1 ptrbits=64
func @f(%n: i64, %p: ptr, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %a: ptr, $1 = slot $s size=8 align=8
  %b: ptr, $2 = slot $1 size=8 align=8
  %c: ptr, $3 = slot $2 size=8 align=8
  $4 = store %b, %one, $3 align=8
  $5 = store %c, %n, $4 align=8
  $e = loop ($l = $5) {
    %x: i64, $6 = load %a, $l align=8
    %m: i64, $7 = load %c, $6 align=8
    %d: i1 = icmp.sge %x, %m
    if %d {
      exit 1, $7
    } else {
      yield
    }
    %y: i64, $8 = load %b, $7 align=8
    %w: i64 = mul %y, %x
    $9 = store %p, %w, $8 align=8
    %t: i64 = add %y, %x
    $10 = store %b, %t, $9 align=8
    %j: i64 = add %x, %one
    $11 = store %a, %j, $10 align=8
    next $11
  }
  %r: i64, $12 = load %b, $e align=8
  %i: i64, $13 = load %a, $12 align=8
  %v: i64 = sub %r, %i
  return %v, $13
}"""
    values = """gir 1 ptrbits=64
func @f(%n: i64, %p: ptr, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64, %i: i64, $e = loop (%y: i64 = %one, %x: i64 = %z, $l = $s) {
    %d: i1 = icmp.sge %x, %n
    if %d {
      exit 1, %y, %x, $l
    } else {
      yield
    }
    %w: i64 = mul %x, %y
    $1 = store %p, %w, $l align=8
    %t: i64 = add %y, %x
    %j: i64 = add %x, %one
    next %t, %j, $1
  }
  %v: i64 = sub %r, %i
  return %v, $e
}"""
    positives.append(("slots that became loop parameters", slots, values))
    for what, old, new in (
        ("the wrong first value", "%y: i64 = %one", "%y: i64 = %z"),
        ("a parameter that forgets its round", "next %t, %j", "next %y, %j"),
        ("two parameters changed places", "next %t, %j", "next %j, %t"),
        ("the two results changed places", "exit 1, %y, %x", "exit 1, %x, %y"),
        ("a value one round too new", "mul %x, %y", "mul %x, %one"),
        ("another end", "icmp.sge %x, %n", "icmp.sgt %x, %n"),
        ("a store gone", "$1 = store %p, %w, $l align=8", "$1 = store %p, %z, $l align=8"),
        ("a result from the round before the last", "%v: i64 = sub %r, %i", "%v: i64 = sub %r, %n"),
        ("a loop that never ends", "next %t, %j", "next %t, %x"),
    ):
        assert old in values
        negatives.append((f"slots that became loop parameters, and {what}", slots, values.replace(old, new)))
    # what an observer sees on the way is compared as well
    seen, sees = (t.replace("store %p, %w, $8 align=8", "store %p, %w, $8 align=8 volatile").replace(
        "store %p, %w, $l align=8", "store %p, %w, $l align=8 volatile") for t in (slots, values))
    positives.append(("slots that became loop parameters beside a volatile store", seen, sees))
    negatives.append(("another volatile store of a loop whose slots became parameters", seen, sees.replace(
        "$1 = store %p, %w, $l align=8 volatile", "$0 = store %p, %z, $l align=8 volatile\n    $1 = store %p, %w, $0 align=8")))
    negatives.append(("a volatile store of another value there", seen, sees.replace(
        "$1 = store %p, %w, $l align=8 volatile", "$0 = store %p, %x, $l align=8 volatile\n    $1 = store %p, %w, $0 align=8")))
    # a slot another store may reach is no parameter
    reach = slots.replace("store %p, %w", "store %q, %w").replace("    %w: i64 = mul", "    %q: ptr = select %d, %p, %b\n    %w: i64 = mul")
    leak = reach.replace("select %d", "select %odd").replace("  %a: ptr, $1", "  %odd: i1 = icmp.eq %n, %one\n  %a: ptr, $1")
    negatives.append(("a slot that a store through a pointer reaches", leak, values))
    # nested, one parameter that nothing needs, one that never changes
    spare = values.replace("(%y: i64 = %one,", "(%same: i64 = %n, %y: i64 = %one,").replace("sge %x, %n", "sge %x, %same").replace("next %t", "next %same, %t")
    positives.append(("a loop parameter that never changes", spare, values))
    negatives.append(("a loop parameter that does change", spare.replace("next %same", "next %x"), values))

    # Objects: an access stays in the object its pointer was made from
    head = "gir 1 ptrbits=64\ntrap 1 \"no\" exit=1\n"
    checked = head + """func @f(%p: ptr, %i: i64, $s) -> (i64, st) {
  %n: i64 = const 8
  %three: i64 = const 3
  %a: ptr, $1 = slot $s size=64 align=8
  %o: i64 = shl %i, %three
  %q: ptr = ptradd %a, %o
  %w: i64 = load %p, $1 align=8
  %bad: i1 = icmp.uge %i, %n
  $3 = trapif %bad, $2 code=1
  %v: i64, $4 = load %q, $3 align=8
  %r: i64 = add %v, %w
  return %r, $4
}""".replace("%w: i64 = load", "%w: i64, $2 = load")
    early = checked.replace("  $3 = trapif %bad, $2 code=1\n  %v: i64, $4 = load %q, $3 align=8", "  %v: i64, $3 = load %q, $2 align=8\n  $4 = trapif %bad, $3 code=1")
    assert early != checked
    positives.append(("a check before its load", checked, checked))
    negatives.append(("a load before the check that keeps it inside its slot", checked, early))
    negatives.append(("a load that says more of its address than is known", checked.replace("load %p, $1 align=8", "load %p, $1 align=1"), checked))
    two = head + """func @g(%i: i64, %j: i64, %x: i64, %p: ptr, $s) -> (i64, st) {
  %three: i64 = const 3
  %a: ptr, $1 = slot $s size=800 align=8
  %b: ptr, $2 = slot $1 size=800 align=8
  %io: i64 = shl %i, %three
  %jo: i64 = shl %j, %three
  %ai: ptr = ptradd %a, %io
  %to: ptr = ptradd %BASE, %jo
  $3 = store %ai, %x, $2 align=8
  $4 = store %to, %j, $3 align=8
  %v: i64, $5 = load %ai, $4 align=8
  return %v, $5
}"""
    kept = lambda t: t.replace("  return %v", "  return %x")
    positives.append(("a store to another slot, one through an argument", two.replace("%BASE", "%b"), kept(two.replace("%BASE", "%b"))))
    positives.append(("a store through an argument beside a slot", two.replace("%BASE", "%p"), kept(two.replace("%BASE", "%p"))))
    negatives.append(("a store to the same slot at another index", two.replace("%BASE", "%a"), kept(two.replace("%BASE", "%a"))))
    met = two.replace("%BASE", "%a").replace("add %a, %jo", "add %a, %io")
    negatives.append(("a store to the same place", met, kept(met)))
    narrow = two.replace("%BASE", "%a").replace("store %to, %j, $3 align=8", "store %to, %h, $3 align=2").replace("  $3 = store", "  %h: i16 = trunc %j\n  $3 = store")
    negatives.append(("a store of two bytes into a value kept", narrow, kept(narrow)))
    gives = head + """struct @S { 0: i64, 8: i64 } size=16 align=8
func @s(%p: ptr sret @S, $s) -> (st) export {
  %n: i64 = const 16
  %z: i8 = const 0
  $1 = memset %p, %z, %n, $s
  return $1
}"""
    words = gives.replace("%z: i8 = const 0", "%z: i64 = const 0\n  %e: i64 = const 8\n  %q: ptr = ptradd %p, %e").replace(
        "$1 = memset %p, %z, %n, $s", "$0 = store %p, %z, $s align=8\n  $1 = store %q, %z, $0 align=8")
    positives.append(("a structure given back, cleared in words its type aligns", gives, words))
    negatives.append(("the same of a pointer that promises nothing", *(t.replace("%p: ptr sret @S", "%p: ptr") for t in (gives, words))))
    code = head + """extern func @k(ptr, st) -> (st)
func @h(%x: i64, %p: ptr, $s) -> (i64, st) {
  %a: ptr, $1 = slot $s size=8 align=8
  $2 = store %a, %x, $1 align=8
  $3 = call @k(%GIVEN, $2)
  %v: i64, $4 = load %a, $3 align=8
  return %v, $4
}"""
    positives.append(("a slot unknown code never saw", code.replace("%GIVEN", "%p"), kept(code.replace("%GIVEN", "%p"))))
    negatives.append(("a slot unknown code was given", code.replace("%GIVEN", "%a"), kept(code.replace("%GIVEN", "%a"))))
    held = code.replace("%GIVEN", "%p").replace("  $2 = store", "  $0 = store %p, %a, $1 align=8\n  $2 = store").replace("store %a, %x, $1", "store %a, %x, $0")
    negatives.append(("a slot whose address unknown code finds in memory", held, kept(held)))
    loaded = held.replace("  $3 = call @k(%p, $2)", "  %l: ptr, $9 = load %p, $2 align=8\n  %z: i64 = const 0\n  $3 = store %l, %z, $9 align=8")
    negatives.append(("a slot written through its address read back", loaded, kept(loaded)))
    # a return out of a loop of a function copied into its caller, and what products and divisions are taken for
    inner = head + """func @first(%n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  $e = loop (%i: i64 = %z, $l = $s) {
    %q: i64 = mul %i, %i
    %c: i1 = icmp.sgt %q, %n
    if %c {
      return %i, $l
    } else {
      yield
    }
    %j: i64 = add %i, %one
    next %j, $l
  }
  return %z, $e
}
func @top(%n: i64, $s) -> (i64, st) {
  %v: i64, $1 = call @first(%n, $s)
  %r: i64 = add %v, %n
  return %r, $1
}"""
    copy = inner[:inner.index("func @top")] + """func @top(%n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %v: i64, $1 = block {
    $e = loop (%i: i64 = %z, $l = $s) {
      %q: i64 = mul %i, %i
      %c: i1 = icmp.sgt %q, %n
      if %c {
        exit 2, %i, $l
      } else {
        yield
      }
      %j: i64 = add %i, %one
      next %j, $l
    }
    yield %z, $e
  }
  %r: i64 = add %v, %n
  return %r, $1
}"""
    positives.append(("a return out of a loop, copied into the caller", inner, copy))
    negatives.append(("a copy that gives the round before", inner, copy.replace("exit 2, %i, $l", "exit 2, %q, $l")))
    negatives.append(("a copy of another product", inner, copy.replace("mul %i, %i", "mul %i, %n")))
    power = head + """func @m(%a: i64, %b: i64, %c: i64, $s) -> (i64, st) {
  %p: i64 = mul %a, %b
  %r: i64, $1 = rem.s %p, %c, $s
  return %r, $1
}"""
    positives.append(("a remainder of a product, its factors changed over", power, power.replace("mul %a, %b", "mul %b, %a")))
    negatives.append(("a remainder of another product", power, power.replace("mul %a, %b", "mul %a, %a")))
    negatives.append(("a remainder that is a quotient", power, power.replace("rem.s", "div.s")))

    half = two.replace("%BASE, %jo", "%ai, %four").replace("  %to:", "  %four: i64 = const 4\n  %to:").replace("%j, $3 align=8", "%j, $3 align=4")
    negatives.append(("a store half over a value kept", half, kept(half)))

    # What one_value leaves out. `bare`: the solver alone has to come to the same, so the rule is not its own witness.
    rounds = """gir 1 ptrbits=64
func @f(%n: i64, %x: i64, %y: i64, $s) -> (i64, i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64, %u: i64, $e = loop (%i: i64 = %z, %a: i64 = %x, %b: i64 = %y, $l = $s) {
    %go: i1 = icmp.ult %i, %n
    if %go {
      yield
    } else {
      exit 1, %i, %a, $l
    }
    %c: i64, $m = if %go {
      yield %a, $l
    } else {
      yield %a, $l
    }
    %j: i64 = add %i, %b
    next %j, %c, %b, $m
  }
  return %r, %u, $e
}"""
    slim = """gir 1 ptrbits=64
func @f(%n: i64, %x: i64, %y: i64, $s) -> (i64, i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %go: i1 = icmp.ult %i, %n
    if %go {
      yield
    } else {
      exit 1, %i, $l
    }
    %j: i64 = add %i, %y
    next %j, $l
  }
  return %r, %x, $e
}"""
    positives.append(("parameters and results of one value", rounds, slim))
    kept_result = slim.replace("%r: i64, $e = loop", "%r: i64, %u: i64, $e = loop").replace("exit 1, %i, $l", "exit 1, %i, %x, $l").replace("return %r, %x", "return %r, %u")
    one_ways = [("parameters of one value", rounds, kept_result)]
    twist = rounds.replace("next %j, %c, %b, $m", "next %j, %c, %one, $m")
    inside = rounds.replace("exit 1, %i, %a, $l", "exit 1, %i, %i, $l")
    negatives.append(("a parameter another round changes", twist, slim))
    negatives.append(("a result that is a value of the last round", inside, slim))
    negatives.append(("an if of two values", rounds.replace("yield %a, $l", "yield %b, $l", 1), slim))
    negatives.append(("the other parameter's value", rounds, slim.replace("return %r, %x", "return %r, %y")))
    for name, text, gone in (("rounds", rounds, 4), ("twist", twist, 3), ("inside", inside, 3)):
        if (n := sum(one_value(f) for f in parse_gir(text).funcs.values())) != gone:
            return False, f"selftest FAIL one_value left out {n} of {name}, not {gone}"

    # an inner loop left with a number the outer one then asks about, and left with the answer
    asked = """gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %z, %sum: i64 = %z, $l = $s) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %sum, $l
    } else {
      yield
    }
    %t: i64, $5 = block {
      %u: i64, $4 = block {
        $1 = loop (%k: i64 = %z, $m = $l) {
          %over: i1 = icmp.uge %k, %i
          if %over {
            exit 1, $m
          } else {
            yield
          }
          %at: ptr = ptradd %p, %k
          %b: i8, $2 = load %at, $m align=1
          %w: i64 = zext %b
          %hit: i1 = icmp.eq %w, %i
          if %hit {
            exit 2, %z, $2
          } else {
            yield
          }
          %k2: i64 = add %k, %one
          next %k2, $2
        }
        yield %one, $1
      }
      %q: i1 = icmp.ne %u, %z
      if %q {
        %v: i64 = add %sum, %i
        exit 1, %v, $4
      } else {
        yield
      }
      yield %sum, $4
    }
    %j: i64 = add %i, %one
    next %j, %t, $5
  }
  return %r, $e
}"""
    a0, a1 = asked.index("      %u: i64, $4 = block {"), asked.index("      yield %sum, $4")
    inner = asked[asked.index("        $1 = loop"):asked.index("        yield %one, $1")].replace("exit 2, %z, $2", "exit 2, %sum, $2")
    straight = asked[:a0] + inner + "      %v: i64 = add %sum, %i\n      yield %v, $1" + asked[a1 + len("      yield %sum, $4"):]
    positives.append(("a loop left with what the question after it leads to", asked, straight))
    negatives.append(("a loop left with another value from before it", asked, straight.replace("exit 2, %sum, $2", "exit 2, %n, $2")))
    negatives.append(("a loop left with a value of its last round", asked, straight.replace("exit 2, %sum, $2", "exit 2, %k, $2")))

    # a loop with two ways out, and a block around it that nothing but its end leaves
    wrapped = """gir 1 ptrbits=64
func @f(%n: i64, %m: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %r: i64, $r = block {
    %q: i64, $q = block {
      %p: i64, $p = loop (%i: i64 = %z, $l = $s) {
        %c: i1 = icmp.eq %i, %n
        if %c {
          exit 3, %n, $l
        } else {
          yield
        }
        %d: i1 = icmp.eq %i, %m
        if %d {
          exit 1, %m, $l
        } else {
          yield
        }
        %j: i64 = add %i, %o
        next %j, $l
      }
      yield %p, $p
    }
    %t: i64 = add %q, %o
    yield %t, $q
  }
  return %r, $r
}
"""
    bare = wrapped.replace("    %q: i64, $q = block {\n", "").replace("      yield %p, $p\n    }\n", "").replace("add %q, %o", "add %p, %o").replace("yield %t, $q", "yield %t, $p").replace("exit 3, %n", "exit 2, %n")
    positives.append(("a block around a loop with two ways out gone", wrapped, bare))
    negatives.append(("a loop's two ways out exchanged", wrapped, bare.replace("exit 2, %n", "exit 9, %n").replace("exit 1, %m", "exit 2, %m").replace("exit 9, %n", "exit 1, %n")))
    negatives.append(("a loop's farther way out taken for the nearer", wrapped, bare.replace("exit 2, %n", "exit 1, %n")))

    product = """gir 1 ptrbits=64
func @f(%n: i32, %k: i32, %q: i32, $s) -> (i32, st) {
  %z: i32 = const 0
  %o: i32 = const 1
  %m0: i32 = mul %k, %q
  %r: i32, $e = loop (%i: i32 = %q, %a: i32 = %z, MORE$l = $s) {
    %go: i1 = icmp.uge %i, %n
    if %go {
      exit 1, %a, $l
    } else {
      yield
    }
    PRODUCT
    %b: i32 = xor %a, %m
    %j: i32 = add %i, %o
    next %j, %b, NEXT$l
  }
  return %r, $e
}"""
    summed = product.replace("MORE", "%m: i32 = %m0, ").replace("PRODUCT", "%m2: i32 = add %m, %k").replace("NEXT", "%m2, ")
    product = product.replace("MORE", "").replace("PRODUCT", "%m: i32 = mul %k, %i").replace("NEXT", "")
    positives.append(("a product with the counter carried as a sum", product, summed))
    negatives.append(("a product carried from another beginning", product, summed.replace("%m: i32 = %m0", "%m: i32 = %z")))
    negatives.append(("a product that grows by something else", product, summed.replace("add %m, %k", "add %m, %n")))
    negatives.append(("a product carried one round ahead", product, summed.replace("xor %a, %m\n", "xor %a, %m2\n")))

    rows = """gir 1 ptrbits=64
func @f(%p: ptr, %w: i64, %n: i64, %from: i64, %d: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %c: i64 = const 3
  START
  %r: i64, $e = loop (%i: i64 = %from, %a: i64 = %z, MORE$l = $s) {
    %go: i1 = icmp.uge %i, %n
    if %go {
      exit 1, %a, $l
    } else {
      yield
    }
    PLACE
    %x: i64, $m = load %q, $l align=1
    %b: i64 = xor %a, %x
    %j: i64 = add %i, %d
    next %j, %b, NEXT$m
  }
  return %r, $e
}"""
    walked = (rows.replace("START", "%t0: i64 = add %w, %from\n  %u0: i64 = shl %t0, %c\n  %q0: ptr = ptradd %p, %u0\n  %e8: i64 = shl %d, %c")
              .replace("MORE", "%q: ptr = %q0, ").replace("PLACE", "%q2: ptr = ptradd %q, %e8").replace("NEXT", "%q2, "))
    rows = rows.replace("START", "").replace("MORE", "").replace("PLACE", "%t: i64 = add %w, %i\n    %u: i64 = shl %t, %c\n    %q: ptr = ptradd %p, %u").replace("NEXT", "")
    positives.append(("an address carried as a pointer", rows, walked))
    negatives.append(("a pointer carried from another beginning", rows, walked.replace("add %w, %from", "add %w, %z")))
    negatives.append(("a pointer that grows by something else", rows, walked.replace("%e8: i64 = shl %d, %c", "%e8: i64 = shl %n, %c")))
    negatives.append(("a pointer carried one round ahead", rows, walked.replace("load %q,", "load %q2,")))

    word = """gir 1 ptrbits=64
trap 1 "x" exit=1
data @w x"0503" align=1
func @f(%p: ptr, %a: i8, $s) -> (i8, st) {
  %t: ptr = symaddr @w
  %z: i64 = const 0
  %o: i64 = const 1
  %n: i64 = const 2
  %r: i8, $e = loop (%i: i64 = %z, %b: i8 = %a, $l = $s) {
    %end: i1 = icmp.uge %i, %n
    if %end {
      exit 1, %b, $l
    } else {
      yield
    }
    %q: ptr = ptradd %t, %i
    %x: i8, $1 = load %q, $l align=1
    %y: i8 = xor %b, %x
    %u: ptr = ptradd %p, %i
    $2 = store %u, %y, $1 align=1
    %j: i64 = add %i, %o
    next %j, %y, $2
  }
  OTHER
  return %r, $e
}
"""
    said = """gir 1 ptrbits=64
trap 1 "x" exit=1
data @w x"0503" align=1
func @f(%p: ptr, %a: i8, $s) -> (i8, st) {
  %o: i64 = const 1
  %k: i8 = const 5
  %h: i8 = const 6
  %y: i8 = xor %a, %k
  $1 = store %p, %y, $s align=1
  %u: ptr = ptradd %p, %o
  %v: i8 = xor %a, %h
  $2 = store %u, %v, $1 align=1
  return %v, $2
}
"""
    positives.append(("a loop over a literal unrolled", word.replace("  OTHER\n", ""), said))
    negatives.append(("a literal read wrong", word.replace("  OTHER\n", ""), said.replace("const 6", "const 7")))
    negatives.append(("a loop over a literal one round short", word.replace("  OTHER\n", ""), said.replace("return %v", "return %y")))
    writes = "func @g(%v: i8, $s) -> (st) {\n  %t: ptr = symaddr @w\n  $1 = store %t, %v, $s align=1\n  return $1\n}\n"
    negatives.append(("bytes another function writes taken for a literal", word.replace("  OTHER\n", "") + writes, said + writes))
    lent = "func @g($s) -> (ptr, st) {\n  %t: ptr = symaddr @w\n  return %t, $s\n}\n"
    negatives.append(("bytes whose address is given away taken for a literal", word.replace("  OTHER\n", "") + lent, said + lent))
    endless = word.replace("  OTHER\n", "").replace("const 2", "const 200")
    negatives.append(("a loop of many rounds taken for two", endless, said))

    # what a function asks first, asked before it calls itself; %SET is what it does before
    tree = """gir 1 ptrbits=64
trap 1 "deep" exit=1
func @f(%t: ptr, %n: i64, %d: i64, $s) -> (i64, st) {
  %zero: i64 = const 0
  %one: i64 = const 1
  %max: i64 = const 99
  %e: i64 = add %d, %one
  %c: i1 = icmp.ugt %e, %max
  $a = trapif %c, $s code=1
SET  %q: i1 = icmp.eq %n, %zero
  if %q {
    return %d, $b
  } else {
    yield
  }
  %l: i64, $l = load %t, $b align=8
CALLS  %r: i64 = xor %x, %y
  return %r, $y
}
"""
    plain = "  %x: i64, $x = call @f(%t, %l, %e, $l)\n  %y: i64, $y = call @f(%t, %x, %e, $x)\n"
    ask = lambda v, n, s: (f"  %{v}e: i64 = add %e, %one\n  %{v}c: i1 = icmp.ugt %{v}e, %max\n  ${v}a = trapif %{v}c, {s} code=1\n"
                           f"  %{v}q: i1 = icmp.eq {n}, %zero\n  %{v}: i64, ${v} = if %{v}q {{\n    yield %e, ${v}a\n  }} else {{\n"
                           f"    %{v}r: i64, ${v}r = call @f(%t, {n}, %e, ${v}a)\n    yield %{v}r, ${v}r\n  }}\n")
    reads = "  %u: i64, $b = load %t, $a align=8\n"
    writes_ = "  %u: i64, $u = load %t, $a align=8\n  %w: i64 = add %u, %one\n  $b = store %t, %w, $u align=8\n"
    one, two_ = tree.replace("CALLS", plain), tree.replace("CALLS", ask("x", "%l", "$l") + ask("y", "%x", "$x"))
    positives.append(("a question asked before the call", one.replace("SET", reads), two_.replace("SET", reads)))
    for what, was, now in (("another answer than the callee's", "yield %e, $ya", "yield %d, $ya"), ("another question than the callee's", "icmp.eq %x, %zero", "icmp.eq %x, %one"),
                           ("a check of the callee's left out", "$xa = trapif %xc,", "$xa = trapif %q,"),
                           ("the call where the answer ends it", "%yq: i1 = icmp.eq", "%yq: i1 = icmp.ne")):
        assert was in two_
        negatives.append((what, one.replace("SET", reads), two_.replace(was, now).replace("SET", reads)))
    negatives.append(("a question behind a store asked without it", one.replace("SET", writes_), two_.replace("SET", writes_)))
    twice = two_.replace("SET", writes_)
    for v in "xy":  # the store and all: the callee then does it again
        twice = twice.replace(f"  %{v}q: i1", f"  %{v}u: i64, ${v}u = load %t, ${v}a align=8\n  %{v}w: i64 = add %{v}u, %one\n  ${v}b = store %t, %{v}w, ${v}u align=8\n  %{v}q: i1")
        twice = twice.replace(f"yield %e, ${v}a", f"yield %e, ${v}b").replace(f"%e, ${v}a)", f"%e, ${v}b)")
    negatives.append(("a question behind a store asked with it", one.replace("SET", writes_), twice))

    # bytes read that were not: only where they are stated readable
    bytes_ = """gir 1 ptrbits=64
extern @c(st) -> (st)
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %two: i64 = const 2
  %one: i64 = const 1
  %zero: i64 = const 0
  readable %p, %n
  %few: i1 = icmp.ult %n, %two
  if %few {
    return %two, $s
  } else {
    yield
  }
  $e = block {
BODY  }
  return %zero, $e
}"""
    apart_ = bytes_.replace("BODY", """    %a: i8, $1 = load %p, $s align=1
    %ka: i8 = const 71
    %ca: i1 = icmp.ne %a, %ka
    if %ca {
      exit 1, $1
    } else {
      yield
    }
    %q: ptr = ptradd %p, %one
    %b: i8, $2 = load %q, $1 align=1
    %kb: i8 = const 69
    %cb: i1 = icmp.ne %b, %kb
    if %cb {
      exit 1, $2
    } else {
      yield
    }
    return %one, $2
""")
    at_once = bytes_.replace("BODY", """    %a: i16, $1 = load %p, $s align=1
    %ka: i16 = const 17735
    %ca: i1 = icmp.ne %a, %ka
    if %ca {
      exit 1, $1
    } else {
      yield
    }
    return %one, $1
""")
    positives.append(("two bytes read at once where they are stated", apart_, at_once))
    unsaid = "  readable %p, %n\n"
    called = lambda t: t.replace(unsaid, unsaid + "  $c = call @c($s)\n").replace("return %two, $s", "return %two, $c").replace("load %p, $s", "load %p, $c")
    for what, change in (("nothing stated", lambda t: t.replace(unsaid, "")), ("fewer stated", lambda t: t.replace(unsaid, "  readable %p, %one\n")),
                         ("not known to be so many", lambda t: t.replace("ult %n, %two", "ult %n, %one")), ("stated before a call into C", called)):
        negatives.append((f"two bytes read at once: {what}", change(apart_), change(at_once)))
    negatives.append(("two bytes read at once: stated by AFTER alone", apart_.replace(unsaid, ""), at_once))
    negatives.append(("more stated than was", apart_.replace(unsaid, "  readable %p, %one\n"), apart_))
    positives.append(("a statement left out", apart_, apart_.replace(unsaid, "")))
    went = lambda t: called(t).replace("call @c($s)", "swapctx %p, %p, $s")
    negatives.append(("two bytes read at once: stated before others ran", went(apart_), went(at_once)))

    # others run while this waits: what memory they may have changed is read again, what they may see is written before
    waits = """gir 1 ptrbits=64
func @f(%m: ptr, %t: ptr, %p: ptr, %x: i64, $s) -> (i64, st) {
  $1 = store %p, %x, $s align=8
  $2 = swapctx %m, %t, $1
  %a: i64, $3 = load %p, $2 align=8
  return %a, $3
}"""
    positives.append(("memory read after others ran", waits, waits.replace("%a", "%b")))
    negatives.append(("memory taken for what it was before others ran", waits, waits.replace("return %a", "return %x")))
    negatives.append(("a store put behind others", waits, waits.replace("$1 = store %p, %x, $s align=8\n  $2 = swapctx %m, %t, $1", "$1 = swapctx %m, %t, $s\n  $2 = store %p, %x, $1 align=8")))
    negatives.append(("others not let run", waits, waits.replace("$2 = swapctx %m, %t, $1", "").replace("$2 align", "$1 align")))
    negatives.append(("others gone on from elsewhere", waits, waits.replace("swapctx %m, %t", "swapctx %t, %m")))

    # what must be shown gets time enough for a busy machine; what must be refused is refused without an answer too
    ample = max(timeout_ms, 60000)
    def places(nodes):
        return [x for n in nodes for x in [(n.op, n.loc), *places(n.body or []), *places(n.else_body or [])]]

    at_ends, above = (places(next(iter(parse_gir(t).funcs.values())).body) for t in positives[0][1:])
    if at_ends != above:
        return False, f"selftest FAIL place lines: {above}, not {at_ends}"
    pairs = [(b, a, ample) for _, b, a in positives] + [(b, a, timeout_ms) for _, b, a in negatives] + [(b, a, ample, True) for _, b, a in one_ways]
    with concurrent.futures.ProcessPoolExecutor(min(5, os.cpu_count() or 1)) as pool:
        rules = pool.submit(prove_rules, ample)
        ahead = pool.submit(ahead_selftest, timeout_ms)
        got = list(pool.map(verify_texts, pairs))
    for (name, _, _), (ok, msg) in zip(positives, got):
        if not ok:
            return False, f"selftest FAIL positive {name}: {msg}"
    for (name, _, _), (ok, msg) in zip(one_ways, got[len(positives) + len(negatives):]):
        if not ok:
            return False, f"selftest FAIL bare {name}: {msg}"
    for (name, _, _), (ok, _) in zip(negatives, got[len(positives):]):
        if ok:
            return False, f"selftest FAIL negative {name}: falsely accepted"

    # Negative: check-certs missing drop: certificate
    bm_c = parse_gir(
        """gir 1 ptrbits=64
trap 1 "ovf" exit=1
func @f(%c: i1, $s) -> (st) {
  $s1 = trapif %c, 1, $s
  return $s1
}"""
    )
    am_c_bad = parse_gir(
        """gir 1 ptrbits=64
trap 1 "ovf" exit=1
func @f(%c: i1, $s) -> (st) {
  return $s
}"""
    )
    am_c_ok = parse_gir(
        """gir 1 ptrbits=64
trap 1 "ovf" exit=1
func @f(%c: i1, $s) -> (st) {
  ; drop: trapif #1 proven false by fact
  return $s
}"""
    )
    if check_certs(bm_c, am_c_bad)[0]:
        return False, "selftest FAIL check-certs accepted missing drop: certificate"
    if not check_certs(bm_c, am_c_ok)[0]:
        return False, "selftest FAIL check-certs rejected valid drop: certificate"

    line = "drop: @f trapif code=1 at a:b.c:3: its condition is the constant 0\n"
    if not check_drops(bm_c, am_c_bad, line)[0]:
        return False, "selftest FAIL check-certs rejected a check gone and one line for it"
    for text in ("", line * 2, line.replace("@f", "@g"), "drop: @f\n"):
        if check_drops(bm_c, am_c_bad, text)[0]:
            return False, f"selftest FAIL check-certs accepted {text!r} for one check gone"

    if why := ahead.result():
        return False, f"selftest FAIL {why}"
    if why := gone_selftest(ample):
        return False, f"selftest FAIL {why}"

    rok, rmsg = rules.result()
    if not rok:
        return False, f"selftest FAIL {rmsg}"

    return True, f"gir_tv: selftest ok ({len(positives)} positive, {len(negatives)} negative, 7 cert checks, {rmsg})"


def gone_selftest(timeout_ms: int) -> str | None:
    """check-gone on programs of which each check is left out by itself: `+` where it can fire and has to be missed,
    `-` where it cannot. None, or what went wrong."""
    head = """gir 1 ptrbits=64
trap 1 "one" exit=1
func @f(%x: i64, %y: i64, %z: i64, %p: ptr, $s0) -> (st) {
  %zero: i64 = const 0
  %one: i64 = const 1
  %two: i64 = const 2
  %lt: i1 = icmp.ult %x, %y
"""
    check = "  %c{n}: i1 = icmp.{p} {a}, {b}\n  $s{n} = trapif %c{n}, $s{m} code=1\n"

    def checks(*cs: str) -> str:
        return "".join(check.format(n=n, m=n - 1, a=c.split()[0], p=c.split()[1], b=c.split()[2]) for n, c in enumerate(cs, 1))

    def loop(grows: str, begin: str, asks: str) -> str:
        """A stack pointer %q that grows by `grows` where it is below %y, and is asked `asks` below that."""
        return f"""  $s1 = loop (%i: i64 = %zero, %q: i64 = {begin}, $l = $s0) {{
    %h: i1 = icmp.uge %i, %x
    if %h {{
      exit 1, $l
    }} else {{
      yield
    }}
    %n: i64, $m = block {{
      %w: i1 = icmp.ult %q, %y
      if %w {{
        %u: i64 = add %q, {grows}
        exit 1, %u, $l
      }} else {{
        yield
      }}
      %c1: i1 = icmp.ugt %q, {asks}
      $k = trapif %c1, $l code=1
      yield %zero, $k
    }}
    %j: i64 = add %i, %one
    next %j, %n, $m
  }}
"""

    cases = [
        ("below what is at most", checks("%x uge %y", "%y ugt %z", "%x uge %z"), "++-"),
        ("at most what is at most", checks("%x ugt %y", "%y ugt %z", "%x uge %z"), "+++"),
        ("in the then arm", "  $s1 = if %lt {\n    %c: i1 = icmp.uge %x, %y\n    $a = trapif %c, $s0 code=1\n    yield $a\n  } else {\n    yield $s0\n  }\n", "-"),
        ("in the else arm", "  $s1 = if %lt {\n    yield $s0\n  } else {\n    %c: i1 = icmp.uge %x, %y\n    $a = trapif %c, $s0 code=1\n    yield $a\n  }\n", "+"),
        ("behind an if with one way out", "  $s1 = if %lt {\n    yield $s0\n  } else {\n    return $s0\n  }\n" + checks("%z eq %z", "%x uge %y").split("\n", 2)[2], "-"),
        ("behind an if with two", "  $s1 = if %lt {\n    yield $s0\n  } else {\n    yield $s0\n  }\n" + checks("%z eq %z", "%x uge %y").split("\n", 2)[2], "+"),
        ("a fact", "  fact %x lo=2 hi=9 cert=1\n" + checks("%x ult %two"), "-"),
        ("a fact that is too weak", "  fact %x lo=1 hi=9 cert=1\n" + checks("%x ult %two"), "+"),
        ("a fact past the end", "  fact %x lo=-2 hi=9 cert=1\n" + checks("%x ugt %y"), "+"),
        ("a remainder", "  %b: i64 = or %y, %one\n  %r: i64 = rem.u.nt %x, %b\n" + checks("%r uge %b"), "-"),
        ("a remainder and one more", "  %b: i64 = or %y, %one\n  %r: i64 = rem.u.nt %x, %b\n  %t: i64 = add %r, %one\n" + checks("%t uge %b"), "+"),
        ("a sum that went round", "  %t: i64 = add %x, %one\n" + checks("%t ult %x"), "+"),
        ("a sum that did not", checks("%x uge %y") + "  %t: i64 = add %x, %one\n" + "  %c2: i1 = icmp.ult %t, %x\n  $s2 = trapif %c2, $s1 code=1\n", "+-"),
        ("the overflow of a sum", checks("%x uge %y") + "  %t: i64, %c2: i1 = addo.u %x, %one\n  $s2 = trapif %c2, $s1 code=1\n", "+-"),
        ("the overflow of a sum with two", checks("%x uge %y") + "  %t: i64, %c2: i1 = addo.u %x, %two\n  $s2 = trapif %c2, $s1 code=1\n", "++"),
        ("a product with a constant", "  fact %x lo=0 hi=0x7fffffffffffffff cert=1\n  %t: i64, %c1: i1 = mulo.u %x, %two\n  $s1 = trapif %c1, $s0 code=1\n", "-"),
        ("a product with a constant, one too far", "  fact %x lo=0 hi=0x8000000000000000 cert=1\n  %t: i64, %c1: i1 = mulo.u %x, %two\n  $s1 = trapif %c1, $s0 code=1\n", "+"),
        ("a product", "  fact %x lo=0 hi=0xffffffff cert=1\n  fact %y lo=0 hi=0xffffffff cert=1\n  %t: i64, %c1: i1 = mulo.u %x, %y\n  $s1 = trapif %c1, $s0 code=1\n", "-"),
        ("a product, one too far", "  fact %x lo=0 hi=0x100000000 cert=1\n  fact %y lo=0 hi=0x100000000 cert=1\n  %t: i64, %c1: i1 = mulo.u %x, %y\n  $s1 = trapif %c1, $s0 code=1\n", "+"),
        ("what is read twice", "  %a: i64, $a = load %p, $s0 align=8\n  %c0: i1 = icmp.uge %a, %y\n  $b = trapif %c0, $a code=1\n  %b: i64, $c = load %p, $b align=8\n  %c1: i1 = icmp.uge %b, %y\n  $s1 = trapif %c1, $c code=1\n", "++"),
        ("a stack that stays below its end", loop("%one", "%zero", "%y"), "-"),
        ("a stack that grows by two", loop("%two", "%zero", "%y"), "+"),
        ("a stack that begins anywhere", loop("%one", "%z", "%y"), "+"),
        ("a stack that is asked more", loop("%one", "%zero", "%x"), "+"),
    ]
    for what, body, want in cases:
        last = max(re.findall(r"^  (\$s\d+) = ", body, re.M), key=lambda v: int(v[2:]))
        text = head + body + f"  return {last}\n}}\n"
        found = list(re.finditer(r"^ *(\$\w+) = trapif %\w+, (\$\w+) code=1\n", text, re.M))
        if len(found) != len(want):
            return f"the case {what!r} has {len(found)} checks"
        for m, w in zip(found, want):
            less = text[:m.start()] + re.sub(re.escape(m[1]) + r"\b", lambda _: m[2], text[m.end():])
            ok, msg = check_gone(parse_gir(text), parse_gir(less), timeout_ms)
            if ok != (w == "-"):
                return f"check-gone {'accepted' if ok else 'rejected'} {what!r}: {msg}"
    # a remainder left out, and one made by a comparison: `-` where the number is below, `=` where it is at most, `+` neither
    ring = loop("%one", "%zero", "%y").replace("icmp.uge %i, %x", "icmp.uge %i, %z").replace("%n: i64, $m = block {", "%t: i64 = add %q, %one\n    %r: i64 = rem.u.nt %t, %x\n    %n: i64, $m = block {").replace("next %j, %n", "next %j, %r")
    for what, body, want in [
        ("x below", checks("%x uge %y") + "  %r: i64 = rem.u.nt %x, %y\n", "-"),
        ("x at most", checks("%x ugt %y") + "  %r: i64 = rem.u.nt %x, %y\n", "="),
        ("x at most a number that may be 0", checks("%x ugt %y") + "  %r: i64, $s2 = rem.u %x, %y, $s1\n", "+"),
        ("x at most a number that is not 0", checks("%x ugt %y", "%y eq %zero") + "  %r: i64, $s3 = rem.u %x, %y, $s2\n", "="),
        ("any x", "  $s1 = trapif %lt, $s0 code=1\n  %r: i64 = rem.u.nt %x, %y\n", "+"),
        ("a place in a ring", "  %e: i1 = icmp.eq %x, %zero\n  $s0 = trapif %e, $s code=1\n" + ring, "="),
        ("a place in a ring, two on", "  %e: i1 = icmp.eq %x, %zero\n  $s0 = trapif %e, $s code=1\n" + ring.replace("%t: i64 = add %q, %one", "%t: i64 = add %q, %two"), "+"),
    ]:
        last = max(re.findall(r"(\$s\d+) = ", body), key=lambda v: int(v[2:]))
        text = head + body + f"  $w = store %p, {'%x' if 'loop' in body else '%r'}, {last} align=8\n" + "  return $w\n}\n"
        if body.startswith("  %e"):
            text = text.replace("%p: ptr, $s0)", "%p: ptr, $s)")
        m = re.search(r"^ *%r: i64(?:, (\$\w+))? = rem\.u(?:\.nt)? (%\w+), (%\w+)(?:, (\$\w+))?\n", text, re.M)
        rest = re.sub(re.escape(m[1]) + r"\b", lambda _: m[4], text[m.end() :]) if m[1] else text[m.end() :]
        plain = text[: m.start()] + re.sub(r"%r\b", m[2], rest)
        made = text[: m.start()] + f"  %r0: i1 = icmp.eq {m[2]}, {m[3]}\n  %r1: i64 = const 0\n  %r: i64 = select %r0, %r1, {m[2]}\n" + rest
        for less, right in ((plain, want == "-"), (made, want in "-=")):
            ok, msg = check_gone(parse_gir(text), parse_gir(less), timeout_ms)
            if ok != right:
                return f"check-gone {'accepted' if ok else 'rejected'} a remainder of {what}: {msg}"
        if check_gone(parse_gir(text), parse_gir(made.replace("%r1: i64 = const 0", "%r1: i64 = const 1")), timeout_ms)[0]:
            return f"check-gone accepted a remainder of {what} that is 1 at the end"
    # nothing but checks may be missing or different
    text = head + "  $a = store %p, %x, $s0 align=8\n" + checks("%x ugt %x").replace("$s0", "$a") + "  return $s1\n}\n"
    less = text.replace("  $s1 = trapif %c1, $a code=1\n", "").replace("return $s1", "return $a")
    if not check_gone(parse_gir(text), parse_gir(less), timeout_ms)[0]:
        return "check-gone rejected a check that is never 1"
    for other in (less.replace("store %p, %x", "store %p, %y"), less.replace("const 2", "const 3"), less.replace("$a = store %p, %x, $s0 align=8\n", "").replace("return $a", "return $s0"),
                  less.replace("  return", "  $b = store %p, %y, $a align=8\n  return").replace("return $a", "return $b"), less.replace("align=8", "align=4")):
        if check_gone(parse_gir(text), parse_gir(other), timeout_ms)[0]:
            return f"check-gone accepted another program: {other}"
    return None


def ahead_selftest(timeout_ms: int) -> str | None:
    """undone on rounds done ahead of a loop: taken out where they are right, and not after one thing in them is
    changed. None, or what went wrong."""
    head = """gir 1 ptrbits=64
trap 1 "one" exit=1
func @f(%d: ptr, %a: ptr, %n: i64, %len: i64, %k: i8, %g0: i64, $s) -> (i64, i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %k16: i64 = const 16
  %m16: i64 = const -16
  %c0: i1 = icmp.ult %n, %len
  %least: i64 = select %c0, %n, %len
  %many: i1 = icmp.uge %least, %k16
  %m: i64 = and %least, %m16
  %de: ptr = ptradd %d, %m
  %ae: ptr = ptradd %a, %m
  %c1: i1 = icmp.ule %de, %a
  %c2: i1 = icmp.ule %ae, %d
  %c3: i1 = or %c1, %c2
  %go: i1 = and %many, %c3
"""
    lanes = """  %b: i64, %g1: i64, $b = if %go {
    %sp: v16xi8 = splat %k
    %no: v2xi64 = splat %z
    %nob: v16xi8 = bitcast %no
    %all: v16xi8, $o = loop (%o: i64 = %z, %x: v16xi8 = %nob, $p = $s) {
      %pa: ptr = ptradd %a, %o
      %va: v16xi8, $p1 = load %pa, $p align=1
      %vx: v16xi8 = xor %va, %sp
      %pd: ptr = ptradd %d, %o
      $p2 = store %pd, %vx, $p1 align=1
      %x2: v16xi8 = xor %x, %va
      %o2: i64 = add %o, %k16
      %e: i1 = icmp.uge %o2, %m
      if %e {
        exit 1, %x2, $p2
      } else {
        yield
      }
      next %o2, %x2, $p2
    }
    %w: v2xi64 = bitcast %all
    %w0: i64 = extract %w lane=0
    %w1: i64 = extract %w lane=1
    %f0: i64 = xor %w0, %w1
    %h32: i64 = const 32
    %h16: i64 = const 16
    %h8: i64 = const 8
    %t0: i64 = shr.u %f0, %h32
    %f1: i64 = xor %f0, %t0
    %t1: i64 = shr.u %f1, %h16
    %f2: i64 = xor %f1, %t1
    %t2: i64 = shr.u %f2, %h8
    %f3: i64 = xor %f2, %t2
    %f4: i8 = trunc %f3
    %f5: i64 = zext %f4
    %g2: i64 = xor %g0, %f5
    yield %m, %g2, $o
  } else {
    yield %z, %g0, $s
  }
"""
    copy = """  %b: i64, %g1: i64, $b = if %go {
    $o = memcpy %d, %a, %least, $s
    yield %least, %g0, $o
  } else {
    yield %z, %g0, $s
  }
"""
    tail = """  %r: i64, %h: i64, $r = loop (%i: i64 = %b, %g: i64 = %g1, $l = $b) {
    %q: i1 = icmp.uge %i, %n
    if %q {
      exit 1, %i, %g, $l
    } else {
      yield
    }
    %t: i1 = icmp.uge %i, %len
    $t = trapif %t, $l code=1
    %qa: ptr = ptradd %a, %i
    %v: i8, $l1 = load %qa, $t align=1
    %y: i8 = xor %v, %k
    %qd: ptr = ptradd %d, %i
    $l2 = store %qd, %y, $l1 align=1
    %v6: i64 = zext %v
    %gn: i64 = xor %g, %v6
    %j: i64 = add %i, %one
    next %j, %gn, $l2
  }
  return %r, %h, $r
}
"""
    plain = tail.replace("    %y: i8 = xor %v, %k\n", "").replace("store %qd, %y", "store %qd, %v").replace("next %j, %gn", "next %j, %g")
    # rows that begin at a difference, and rounds that are the least of what is left behind each beginning
    behind = """gir 1 ptrbits=64
trap 1 "one" exit=1
func @f(%d: ptr, %dn: i64, %a: ptr, %an: i64, %n: i64, %k: i64, %from: i64, $s) -> (st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %k16: i64 = const 16
  %to: i64 = sub %n, %k
  %c0: i1 = icmp.ult %to, %dn
  %r0: i64 = sub %dn, %to
  %left: i64 = select %c0, %r0, %z
  %c1: i1 = icmp.ult %from, %an
  %r1: i64 = sub %an, %from
  %has: i64 = select %c1, %r1, %z
  %c2: i1 = icmp.ult %has, %k
  %m0: i64 = select %c2, %has, %k
  %c3: i1 = icmp.ult %left, %m0
  %m: i64 = select %c3, %left, %m0
  %many: i1 = icmp.uge %m, %k16
  %p: ptr = ptradd %d, %to
  %pe: ptr = ptradd %p, %m
  %q: ptr = ptradd %a, %from
  %qe: ptr = ptradd %q, %m
  %c4: i1 = icmp.ule %pe, %q
  %c5: i1 = icmp.ule %qe, %p
  %c6: i1 = or %c4, %c5
  %go: i1 = and %many, %c6
  %b: i64, $b = if %go {
    $o = memcpy %p, %q, %m, $s
    yield %m, $o
  } else {
    yield %z, $s
  }
  $r = loop (%i: i64 = %b, $l = $b) {
    %e: i1 = icmp.uge %i, %k
    if %e {
      exit 1, $l
    } else {
      yield
    }
    %x: i64, %xo: i1 = addo.u %to, %i
    $t0 = trapif %xo, $l code=1
    %y: i64, %yo: i1 = addo.u %from, %i
    $t1 = trapif %yo, $t0 code=1
    %yn: i1 = icmp.uge %y, %an
    $t2 = trapif %yn, $t1 code=1
    %qa: ptr = ptradd %a, %y
    %v: i8, $l1 = load %qa, $t2 align=1
    %xn: i1 = icmp.uge %x, %dn
    $t3 = trapif %xn, $l1 code=1
    %qd: ptr = ptradd %d, %x
    $l2 = store %qd, %v, $t3 align=1
    %j: i64 = add %i, %one
    next %j, $l2
  }
  return $r
}
"""
    far = head.replace("%m: i64 = and %least, %m16", "%m: i64 = or %least, %z")
    wrong = {
        "rounds the check stops": (head + lanes + tail, "select %c0, %n, %len", "select %c0, %n, %n"),
        "a number of rounds that is no multiple of 16": (head + lanes + tail, "and %least, %m16", "or %least, %z"),
        "none of 16 rounds": (head + lanes + tail, "icmp.uge %least, %k16", "icmp.uge %least, %one"),
        "rows that overlap": (head + lanes + tail, "and %many, %c3", "and %many, %many"),
        "rows that overlap one way": (head + lanes + tail, "or %c1, %c2", "or %c1, %many"),
        "rows apart by less": (head + lanes + tail, "ptradd %d, %m\n", "ptradd %d, %k16\n"),
        "another operation": (head + lanes + tail, "v16xi8 = xor %va, %sp", "v16xi8 = or %va, %sp"),
        "another number": (head + lanes + tail, "splat %k\n", "splat %f9\n"),
        "more alignment": (head + lanes + tail, "load %pa, $p align=1", "load %pa, $p align=16"),
        "another place": (head + lanes + tail, "ptradd %d, %o", "ptradd %a, %o"),
        "a round of lanes too few": (head + lanes + tail, "%e: i1 = icmp.uge", "%e: i1 = icmp.ule"),
        "8 bytes on": (head + lanes + tail, "add %o, %k16", "add %o, %len"),
        "half of what was gathered": (head + lanes + tail, "xor %w0, %w1", "or %w0, %w0"),
        "gathered with another operation": (head + lanes + tail, "xor %x, %va", "add %x, %va"),
        "gathered from 1 on": (head + lanes + tail, "%no: v2xi64 = splat %z\n", "%no: i128 = const 1\n"),
        "what was there forgotten": (head + lanes + tail, "xor %g0, %f5", "or %f5, %z"),
        "one round less told": (head + lanes + tail, "yield %m, %g2", "yield %k16, %g2"),
        "a state from before": (head + lanes + tail, "%g2, $o\n", "%g2, $s\n"),
        "what the if gave asked for after": (head + lanes + tail, "return %r, %h", "return %b, %h"),
        "a copy of what is changed": (far + copy + tail, "", ""),
        "a copy of overlapping rows": (far + copy + plain, "and %many, %c3", "and %many, %many"),
        "a copy the other way": (far + copy + plain, "memcpy %d, %a", "memcpy %a, %d"),
        "a copy one byte short": (far + copy + plain, "memcpy %d, %a, %least", "memcpy %d, %a, %k16"),
        "rounds past what is left of a row": (behind, "select %c3, %left, %m0", "select %c3, %m0, %m0"),
        "what is left of a row off by one": (behind, "sub %dn, %to", "sub %dn, %one"),
    }

    # a sum that is there again gets a name, and what could be so before still can
    a, b, i = z3.BitVecs("a b i", 64)
    for fs, so in (([z3.UGE(i + a - b, 5), z3.ULE(a - b, 3), i == 2, a == 9], z3.sat), ([z3.UGE(i + b - a, 5), z3.ULE(b - a, 3), i == 2, b == 4], z3.sat),
                   ([z3.UGE(i + a - b, 5), z3.ULE(a - b, 3), i == 1], z3.unsat)):
        s, named = z3.Solver(), sums_named(fs)
        s.add(*named)
        if s.check() != so or not any("sum!" in str(f) for f in named):
            return "a sum named is not what it was"
    def taken(text: str, ms: int = timeout_ms) -> int:
        mod = parse_gir(text)
        return undone(mod.funcs["@f"], mod, ms)
    for what, text in (("lanes", head + lanes + tail), ("a copy", far + copy + plain), ("a copy between ends of rows", behind)):
        if taken(text, max(timeout_ms, 60000)) != 1:  # ample: a busy machine is no counterexample
            return f"{what} ahead of a loop not shown"
    for what, (text, old, new) in wrong.items():
        if old and text.count(old) != 1:
            return f"the case {what!r} does not apply"
        text = text.replace(old, new) if old else text
        if taken(text.replace("%f9", "%k9").replace("  %z: i64 = const 0\n", "  %z: i64 = const 0\n  %k9: i8 = const 9\n", 1)):
            return f"rounds ahead of a loop accepted with {what}"

    # a byte looked for by lanes ahead of the loop that looks for it
    looks = """gir 1 ptrbits=64
trap 1 "past the end" exit=1

func @f(%0: ptr, %1: i64, %2: i64, %3: i64, $4) -> (i64, st) {
  %5: i64 = const 16
  %6: i64 = const 0
  %7: i64 = const 3
  %8: i64 = const 8
  %9: i64 = const 1
  readable %0, %1
  %10: i1 = icmp.uge %1, %5
  %11: i64, $12 = if %10 {
    %13: i64 = sub %1, %5
    %14: i8 = trunc %3
    %15: v16xi8 = splat %14
    %16: i64, $17 = loop (%18: i64 = %2, $19 = $4) {
      %20: i1 = icmp.ugt %18, %13
      if %20 {
        exit 1, %18, $19
      } else {
        yield
      }
      %21: ptr = ptradd %0, %18
      %22: v16xi8, $23 = load %21, $19 align=1
      %24: v16xi8 = vicmp.eq %22, %15
      %25: v2xi64 = bitcast %24
      %26: i64 = extract %25 lane=0
      %27: i64 = extract %25 lane=1
      %28: i64 = or %26, %27
      %29: i1 = icmp.ne %28, %6
      if %29 {
        %30: i1 = icmp.eq %26, %6
        %31: i64 = select %30, %27, %26
        %32: i64 = ctz %31
        %33: i64 = shr.u %32, %7
        %34: i64 = select %30, %8, %6
        %35: i64 = add %18, %34
        %36: i64 = add %33, %35
        exit 1, %36, $23
      } else {
        yield
      }
      %37: i64 = add %18, %5
      next %37, $23
    }
    yield %16, $17
  } else {
    yield %2, $4
  }
  %38: i64, $39 = loop (%40: i64 = %11, $41 = $12) {
    %42: i1 = icmp.ult %40, %1
    if %42 {
      yield
    } else {
      exit 1, %1, $41
    }
    %43: ptr = ptradd %0, %40
    %44: i8, $45 = load %43, $41 align=1
    %46: i64 = zext %44
    %47: i1 = icmp.eq %3, %46
    if %47 {
      exit 1, %40, $45
    } else {
      yield
    }
    %48: i64 = add %40, %9
    next %48, $45
  }
  return %38, $39
}"""
    for what, old, new in (("the next byte left out", "add %33, %35", "add %33, %8"), ("the last hit, not the first", "ctz %31", "clz %31"),
                           ("what differs for what is the same", "vicmp.eq", "vicmp.ne"), ("another byte", "trunc %3", "trunc %2"),
                           ("one byte past the end", "sub %1, %5", "sub %1, %8"), ("fewer than 16 bytes", "icmp.uge %1, %5", "icmp.uge %1, %8"),
                           ("nothing stated", "  readable %0, %1\n", ""), ("fewer bytes stated", "readable %0, %1", "readable %0, %5"),
                           ("another row", "ptradd %0, %18", "ptradd %0, %13"), ("steps of 17", "%37: i64 = add %18, %5", "%37: i64 = add %29x, %5"),
                           ("half of the lanes asked", "%28: i64 = or %26, %27", "%28: i64 = or %26, %26"), ("more alignment", "load %21, $19 align=1", "load %21, $19 align=16")):
        text = looks.replace(old, new).replace("  %37: i64 = add %29x", "  %29x: i64 = add %18, %9\n      %37: i64 = add %29x")
        if looks.count(old) != 1:
            return f"the case {what!r} does not apply"
        if taken(text):
            return f"a byte looked for ahead of a loop accepted with {what}"
    freed = looks.replace("trap 1", "extern @c(st) -> (st)\ntrap 1", 1)
    for what, text in (("a call into C after it was stated", freed.replace("  %10: i1", "  $c = call @c($4)\n  %10: i1").replace("= $4)", "= $c)").replace("yield %2, $4", "yield %2, $c")),):
        if taken(text):
            return f"a byte looked for ahead of a loop accepted with {what}"
    if taken(looks, max(timeout_ms, 60000)) != 1:
        return "a byte looked for ahead of a loop not shown"
    return None


def main() -> int:
    ap = argparse.ArgumentParser(prog="gir_tv.py")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_ver = sub.add_parser("verify")
    p_ver.add_argument("before")
    p_ver.add_argument("after")
    p_ver.add_argument("--func", default=None)
    p_ver.add_argument("--timeout-ms", type=int, default=5000)
    p_ver.add_argument("--require-z3", action="store_true")

    p_rules = sub.add_parser("check-rules")
    p_rules.add_argument("--timeout-ms", type=int, default=5000)
    p_rules.add_argument("--require-z3", action="store_true")

    p_cert = sub.add_parser("check-certs")
    p_cert.add_argument("before")
    p_cert.add_argument("after")
    p_cert.add_argument("--drops", help="the file lowend opt --no-pass inline --drops wrote")

    p_gone = sub.add_parser("check-gone")
    p_gone.add_argument("before")
    p_gone.add_argument("after")
    p_gone.add_argument("--timeout-ms", type=int, default=5000)
    p_gone.add_argument("--require-z3", action="store_true")

    p_self = sub.add_parser("selftest")
    p_self.add_argument("--timeout-ms", type=int, default=5000)
    p_self.add_argument("--require-z3", action="store_true")

    args = ap.parse_args()

    if args.cmd == "check-certs":
        try:
            bm = parse_gir(open(args.before, encoding="utf-8").read())
            am = parse_gir(open(args.after, encoding="utf-8").read())
            drops = open(args.drops, encoding="utf-8").read() if args.drops else None
        except (OSError, GirParseError) as exc:
            print(f"gir_tv: {exc}", file=sys.stderr)
            return 2
        ok, msg = check_certs(bm, am) if drops is None else check_drops(bm, am, drops)
        print(msg)
        return 0 if ok else 1

    if not require_z3(args.require_z3):
        return 0

    if args.cmd == "check-rules":
        ok, msg = prove_rules(args.timeout_ms)
        print(msg)
        return 0 if ok else 1

    if args.cmd == "check-gone":
        try:
            pair = [parse_gir(open(f, encoding="utf-8").read()) for f in (args.before, args.after)]
        except (OSError, GirParseError) as exc:
            print(f"gir_tv: {exc}", file=sys.stderr)
            return 2
        ok, msg = check_gone(*pair, args.timeout_ms)
        print(msg)
        return 0 if ok else 1

    if args.cmd == "selftest":
        ok, msg = run_selftest(args.timeout_ms)
        print(msg)
        return 0 if ok else 1

    if args.cmd == "verify":
        try:
            bm = parse_gir(open(args.before, encoding="utf-8").read())
            am = parse_gir(open(args.after, encoding="utf-8").read())
        except (OSError, GirParseError) as exc:
            print(f"gir_tv: {exc}", file=sys.stderr)
            return 2
        ok, msg = verify_modules(bm, am, args.func, args.timeout_ms)
        print(msg)
        return 0 if ok else 1

    return 2


if __name__ == "__main__":
    sys.exit(main())
