#!/usr/bin/env python3
"""tv_break.py - is what the translation validator proves so? The optimised text of small programs is broken at
random, one place at a time. A broken text that gives another answer to some written argument must be refused.

Usage: tv_break.py LOWEND DIR [SEED [COUNT]]     DIR holds the .gir that mini_test.sh made of tests/mini/*.mini
"""
import collections
import concurrent.futures
import os
import random
import re
import subprocess
import sys

tool, at = sys.argv[1], sys.argv[2]
rnd = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
count = int(sys.argv[4]) if len(sys.argv) > 4 else 40
try:
    import z3  # noqa: F401
except ImportError:
    print("tv_break: skipped (no z3)")
    sys.exit(0)
progs = sorted(f[:-5] for f in os.listdir("tests/mini") if f.endswith(".mini"))
PREDS = "eq ne slt sle sgt sge ult ule ugt uge".split()


def answers(path, prog):
    out = []
    for args in re.findall(r"^#> (.*) => ", open(f"tests/mini/{prog}.mini", encoding="utf-8").read(), re.M):
        r = subprocess.run([tool, "run", "--steps", "20000000", path, "@main", *args.split()], capture_output=True, text=True)
        out.append((r.returncode, r.stdout, r.stderr if r.returncode == 1 else "", "ran out of steps" in r.stderr))
    return out


def broken(text):
    lines = text.split("\n")
    for i in rnd.sample(range(len(lines)), len(lines)):
        old = new = lines[i]
        if m := re.search(r"icmp\.(\w+)", old):
            new = old.replace(m[0], "icmp." + rnd.choice([p for p in PREDS if p != m[1]]))
        elif m := re.search(r"= const (-?\d+)(?= |$)", old):
            new = old.replace(m[0], f"= const {int(m[1]) + rnd.choice((-1, 1))}")
        elif m := re.search(r"= (add|sub|mul|shl|shr\.s|shr\.u|and) (%\d+), (%\d+)", old):
            new = old.replace(m[0], rnd.choice((f"= {rnd.choice(('add', 'sub', 'mul', 'xor'))} {m[2]}, {m[3]}",
                                                f"= {m[1]} {m[3]}, {m[2]}", f"= {m[1]} {m[2]}, {m[2]}")))
        elif m := re.search(r"(yield|next|exit \d+,|return) (%\d+), (%\d+)", old):
            new = old.replace(m[0], f"{m[1]} {m[3]}, {m[2]}")
        elif (m := re.search(r"store (%\d+), (%\d+),", old)) and (vals := re.findall(r"(%\d+): i64", "\n".join(lines[:i]))):
            new = old.replace(m[2] + ",", rnd.choice(vals) + ",")
        if new != old:
            lines[i] = new
            return "\n".join(lines), f"`{old.strip()}` as `{new.strip()}`"
    return None


def judge(job):
    k, prog, text, how = job
    path, before = f"{at}/broken{k}.gir", f"{at}/{prog}.gir"
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    if subprocess.run([tool, "check", path], capture_output=True).returncode:
        return "not valid", prog, how
    want = answers(before, prog)
    if any(a[3] for a in want):
        return "NO ANSWER", prog, how  # the program as written must end: else a text as good as it seems another
    if answers(path, prog) == want:
        return "the same answers", prog, how
    try:
        r = subprocess.run([sys.executable, "tests/gir_tv.py", "verify", before, path, "--timeout-ms", "1500"], capture_output=True, timeout=30)
    except subprocess.TimeoutExpired:
        return "refused", prog, how
    return "PROVED" if r.returncode == 0 else "refused", prog, how


jobs = []
while len(jobs) < count:
    prog = rnd.choice(progs)
    got = broken(subprocess.run([tool, "opt", f"{at}/{prog}.gir"], capture_output=True, text=True, check=True).stdout)
    if got:
        jobs.append((len(jobs), prog, *got))
with concurrent.futures.ThreadPoolExecutor(4) as pool:
    done = list(pool.map(judge, jobs))
said = collections.Counter(d[0] for d in done)
for d in done:
    if d[0] == "PROVED":
        print(f"tv_break: FAIL {d[1]}, {d[2]}: another answer, and proved equal")
    if d[0] == "NO ANSWER":
        print(f"tv_break: FAIL {d[1]} does not end in so many steps")
if said["PROVED"] or said["NO ANSWER"] or said["refused"] < count // 3:
    print(f"tv_break: FAIL {dict(said)}")
    sys.exit(1)
print(f"tv_break: ok ({said['refused']} broken texts with another answer refused, {said['the same answers']} with the same answers)")
