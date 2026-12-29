#!/usr/bin/env python3
"""manual_test.py - what the README and the manual say is so.

  1. every ```gir block verifies, compiles at -O0 and -O1, and gives what its `; run: @f ARGS => RESULT`
     lines say (`exit N` for a trap), in the interpreter and built; one with `; build: ARGS => OUTPUT` is built and run, as are docs/manual/*.gir;
  2. gir.md names every operation of src/g_ops.inc, and tool.md every pass and every command;
  3. relative links lead to files, and to none that public.manifest leaves out;
  4. README.md and README.ko.md show the same code, links to files and version, which is lowend.h's.
Usage: manual_test.py LOWEND
"""
import os
import pathlib
import re
import subprocess
import sys
import tempfile

tool = sys.argv[1]
pages = sorted(pathlib.Path("docs/manual").glob("*.md")) + [p for p in map(pathlib.Path, ("README.md", "README.ko.md")) if p.exists()]
bad = blocks = runs = links = 0
manifest = pathlib.Path("public.manifest")
left_out = manifest.read_text().split("[exclude]")[1].split("[")[0].split() if manifest.exists() else []


def say(msg):
    global bad
    bad += 1
    print(f"manual_test: {msg}")


def lowend(*args):
    return subprocess.run([tool, *args], capture_output=True, text=True, timeout=60)


def built(src, text, where):
    global runs
    for line in re.findall(r"^; build: (.*)$", text, re.M):
        runs += 1
        args, want = line.split("=> ")
        exe = str(pathlib.Path(tmp, "built"))
        r = lowend("build", str(src), "-o", exe)
        got = subprocess.run([exe, *args.split()], capture_output=True, text=True, timeout=60).stdout.strip() if r.returncode == 0 else r.stderr
        if got != want:
            say(f"{where}: the program gives {got!r}, not {want!r}")


with tempfile.TemporaryDirectory() as tmp:
    for p in sorted(pathlib.Path("docs/manual").glob("*.gir")):
        built(p, p.read_text(encoding="utf-8"), str(p))
    f = pathlib.Path(tmp, "m.gir")
    for p in pages:
        text = p.read_text(encoding="utf-8")
        for m in re.finditer(r"^```gir\n(.*?)^```$", text, re.M | re.S):
            blocks += 1
            where = f"{p}:{text[:m.start()].count(chr(10)) + 1}"
            f.write_text(m[1], encoding="utf-8")
            for how in (["check"], ["asm", "-O0"], ["asm", "-O1"]):
                r = lowend(*how, str(f))
                if r.returncode:
                    say(f"{where}: {' '.join(how)}: {r.stderr.strip()}")
            built(f, m[1], where)
            for line in re.findall(r"^; run: (.*)$", m[1], re.M):
                runs += 1
                call, want = line.split(" => ")
                r = lowend("run", str(f), *call.split())
                got = f"exit {r.returncode}" if r.returncode else " ".join(r.stdout.split())
                if got != want:
                    say(f"{where}: {call} gives {got}, not {want}")
                exe = str(pathlib.Path(tmp, "called"))
                r = lowend("build", str(f), call.split()[0], "-o", exe)
                if r.returncode:
                    say(f"{where}: build {call}: {r.stderr.strip()}")
                    continue
                r = subprocess.run([exe, *call.split()[1:]], capture_output=True, text=True, timeout=60)
                got = f"exit {r.returncode}" if r.returncode else " ".join(r.stdout.split())
                if got != want:
                    say(f"{where}: {call} built gives {got}, not {want}")
        for to in re.findall(r"\]\(([^)#:]+)\)", text):
            links += 1
            file = os.path.normpath(p.parent / to)
            if not os.path.exists(file) and os.path.exists("LICENSE"):  # the copies tests make have less
                say(f"{p}: no file {to}")
            if any(file == x or x.endswith("/") and (file + "/").startswith(x) for x in left_out):
                say(f"{p}: {to} is not in the public tree: link to the site")

words = set(re.findall(r"[a-z][a-z0-9.]*", " ".join(re.findall(r"`([^`\n]+)`", pathlib.Path("docs/manual/gir.md").read_text()))))
ops = re.findall(r'^G_(?:OP\(\w+,\s*|YIELD\()"([a-z0-9.]+)"', pathlib.Path("src/g_ops.inc").read_text(), re.M)
for op in ops:
    if not any(w == op or w.startswith(op + ".") for w in words):
        say(f"docs/manual/gir.md does not name {op}")
page = pathlib.Path("docs/manual/tool.md").read_text()
passes = re.findall(r'^    \{"(\w+)", ', pathlib.Path("src/g_pass.c").read_text(), re.M) + re.findall(r'\{"(\w+)", L_F_', pathlib.Path("src/api.c").read_text())
for name in passes:
    if f"| `{name}` |" not in page:
        say(f"docs/manual/tool.md does not name the pass {name}")
for name in re.findall(r"lowend (\w+) ", lowend().stderr):
    if f"\nlowend {name} " not in page:
        say(f"docs/manual/tool.md does not show {name}")
if len(ops) < 80 or len(passes) < 10 or blocks < 5:
    say(f"read too little: {len(ops)} operations, {len(passes)} passes, {blocks} blocks")

if pathlib.Path("README.md").exists():
    en, ko = (pathlib.Path(n).read_text(encoding="utf-8") for n in ("README.md", "README.ko.md"))
    for what, pat in (("code", r"^```.*?^```$"), ("links", r"\]\((?!README)([^)]+)\)"), ("version", r"v\d+\.\d+\.\d+")):
        if re.findall(pat, en, re.M | re.S) != re.findall(pat, ko, re.M | re.S):
            say(f"README.md and README.ko.md differ in their {what}")
    v = "v" + ".".join(re.findall(r"define LOWEND_VERSION_\w+ (\d+)", pathlib.Path("include/lowend.h").read_text()))
    if v not in en.split("\n")[0]:
        say(f"README.md's first line does not say {v}")

print(f"manual_test: {'FAIL' if bad else 'ok'} ({blocks} modules, {runs} runs, {len(ops)} operations, {links} links)")
sys.exit(bad != 0)
