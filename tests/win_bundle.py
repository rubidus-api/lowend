#!/usr/bin/env python3
"""win_bundle.py - the tests of the Windows target, packed to be run on a Windows apart.

Usage: python3 tests/win_bundle.py make LOWEND BUILD_TESTS_DIR DIR [BIN]   after `make test-win`
       python3 tests/win_bundle.py check DIR

make fills DIR with programs and run.cmd, which runs every one and keeps what each printed and its
exit status in DIR/o; check, once o is back, holds that against the answers written at make
(DIR/want.json, from lowend run and the written answers of tests/mini). wine runs the same tests every
day (tests/cross_native.sh); this says whether Windows itself agrees. With BIN, a folder of Windows
programs that has as.exe, ld.exe, llvm-mc.exe and ld.lld.exe, lowend.exe builds with them there too.
A program whose name starts with n has no C library: what it prints is compared with its line ends.
"""
import concurrent.futures
import json
import os
import shutil
import subprocess
import sys

G, LL = ("x86_64-w64-mingw32-as", "x86_64-w64-mingw32-ld"), ("llvm-mc", "ld.lld")


def hex_of(v: int) -> str:  # an i64 as the program prints it
    return str(v) if v < 65536 else f"0x{v:016x}"


def make(tool: str, tests: str, out: str, tools: str = "") -> None:
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(os.path.join(out, "x"))
    builds, runs, copies = {}, [], []

    def program(src, fn, level, pair, *libc):
        return builds.setdefault((src, fn, level, pair, *libc), f"{'n' if libc else 'b'}{len(builds)}.exe")

    mini = f"{tests}/win-mini"
    for f in sorted(os.listdir(mini)):
        if f.endswith(".lines"):
            for level, pair, *libc in (("-O0", G), ("-O1", LL), ("-O0", LL, "none"), ("-O1", G, "none")):
                exe = program(f"{mini}/{f[:-6]}.gir", "main", level, pair, *libc)
                for line in open(f"{mini}/{f}", encoding="utf-8").read().splitlines():
                    args, want = line.split("|", 1)
                    if want.startswith("exit "):
                        code, text = want[5:].split(": ", 1)
                        runs.append((exe, args, int(code), "", f"lowend: {text}\n"))
                    else:
                        runs.append((exe, args, 0, want + "\n", ""))
    own = f"{tests}/win-own"
    lists = [("tests/golden/native_a64.gir", "own.runs"), (f"{own}/isel.gir", "isel.all"), (f"{own}/mem.gir", "isel.mem")]
    lists += [x for m in ("ops", "wide") for x in ((f"{own}/{m}.gir", f"{m}.all"), (f"{own}/{m}_t.gir", f"{m}.traps"))]
    ask = []
    for src, name in lists:
        for line in open(f"{own}/{name}", encoding="utf-8").read().splitlines():
            fn, _, args = line.partition(" ")
            ask.append((src, fn, args, [program(src, fn, "-O0", LL), program(src, fn, "-O1", G)]))

    def answer(q):
        r = subprocess.run([tool, "run", q[0], "@" + q[1], *q[2].split()], capture_output=True, text=True, timeout=60)
        return [(exe, q[2], r.returncode, r.stdout, r.stderr) for exe in q[3]]

    def build(item):
        (src, fn, level, (a, l), *libc), exe = item
        env = dict(os.environ, LOWEND_AS=a, LOWEND_LD=l)
        subprocess.run([tool, "build", "--target", "x86-64-windows", *(["--libc", *libc] if libc else []), level, src, "@" + fn, "-o", f"{out}/x/{exe}"], check=True, env=env,
                       capture_output=True, timeout=60)

    text = "".join(f"line {k}\n" for k in range(30000))
    with open(f"{out}/x/in.txt", "w", newline="") as f:
        f.write(text)
    for level, pair in (("-O0", G), ("-O1", LL)):  # kernel32.dll
        for fn, args, want in (("cat", "<x\\in.txt", f"{text}{hex_of(len(text))}\n"), ("six", "", "102\n8192\n"), ("thread", "", "0\n42\n1042\n"), ("close", "", "0\n6\n")):
            runs.append((program("tests/golden/floor_win.gir", fn, level, pair, "none"), args, 0, want, ""))
    crt = f"{tests}/win-crt"
    said = open(f"{crt}/want").read().split("to stderr\n")
    for k in range(1, 5):  # C of the Universal CRT
        copies.append((f"{crt}/crt{k}.exe", f"crt{k}.exe"))
        runs.append((f"crt{k}.exe", '"a b" c', 7, said[0], "to stderr\n"))
    for f in ("ucrt-own", "kernel32-own"):  # every name lowend knows is there
        copies.append((f"{crt}/{f}.exe", f"{f}.exe"))
        runs.append((f"{f}.exe", "", 0, "0\n", ""))
    copies += [(f"{tests}/win-args/{f}.exe", f"{f}.exe") for f in ("both", "none", "ucrt")]
    runs.append(("both.exe", "x\\none.exe x\\ucrt.exe", 0, None, ""))  # arguments split as ucrtbase.dll does
    with concurrent.futures.ThreadPoolExecutor(8) as ex:
        for some in ex.map(answer, ask):
            runs += some
        list(ex.map(build, builds.items()))
    c = f"{tests}/win-c"
    n = subprocess.run([sys.executable, "tests/aapcs_gen.py", os.devnull, os.devnull, "x86-64-windows"], capture_output=True, text=True, check=True).stdout
    for f in sorted(os.listdir(c)):
        if f.endswith(("-O0", "-O1")):
            copies.append((f"{c}/{f}", f"c{len(copies)}.exe"))
            runs.append((copies[-1][1], "", 0, n, ""))
    for level in ("-O0", "-O1"):
        copies.append((f"{tests}/win-threads/race{level}", f"race{level}.exe"))
        runs += [(f"race{level}.exe", str(k), 0, "0\n", "") for k in range(5)]  # 5 and 6 need two processors, and take minutes on one
        copies.append((f"{tests}/win-unwind/unwind{level}.exe", f"unwind{level}.exe"))
        runs.append((f"unwind{level}.exe", "", 0, None, ""))  # it checks itself, and says how much
    h = f"{tests}/win-host"
    copies += [(f"{h}/build/lowend.exe", "lowend.exe"), (f"{h}/win_host_test.exe", "win_host_test.exe")]
    if tools:
        os.makedirs(f"{out}/t")
        for f in os.listdir(tools):
            if f.endswith(".dll") or f in ("as.exe", "ld.exe", "llvm-mc.exe", "ld.lld.exe"):
                shutil.copyfile(f"{tools}/{f}", f"{out}/t/{f}")
    runs.append(("win_host_test.exe", "x\\lowend.exe" + " t" * bool(tools), 0, None, ""))
    for a, b in copies:
        shutil.copyfile(a, f"{out}/x/{b}")
    with open(f"{out}/run.cmd", "w", newline="\r\n") as f:
        f.write("@echo off\ncd /d %~dp0\nmkdir o\n")
        for k, (exe, args, *_) in enumerate(runs):
            f.write(f"x\\{exe} {args} >o\\{k}.o 2>o\\{k}.e\n>>o\\rc echo {k} %errorlevel%\n")
    json.dump(runs, open(f"{out}/want.json", "w"))
    print(f"win_bundle: {len(builds) + len(copies)} programs, {len(runs)} runs")


def check(out: str) -> int:
    runs = json.load(open(f"{out}/want.json"))
    rc = dict(line.split() for line in open(f"{out}/o/rc").read().splitlines())
    bad = 0
    for k, (exe, args, code, so, se) in enumerate(runs):
        got = [int(rc.get(str(k), -999999))]
        got += [open(f"{out}/o/{k}.{e}", newline="", encoding="utf-8").read().replace("\r\n", "\r\n" if exe[0] == "n" else "\n") if os.path.exists(f"{out}/o/{k}.{e}") else None for e in "oe"]
        if so is None:
            print(f"win_bundle: {exe}: {(got[1] or '').strip()}")
        if got[0] != code or (so is not None and got[1] != so) or got[2] != se:
            bad += 1
            if bad <= 10:
                print(f"win_bundle: FAIL {exe} {args}: {got}, want {[code, so, se]}")
    print(f"win_bundle: {'FAIL' if bad else 'ok'} ({len(runs)} runs on Windows, {bad} wrong)")
    return bad != 0


if len(sys.argv) in (5, 6) and sys.argv[1] == "make":
    make(*sys.argv[2:])
elif len(sys.argv) == 3 and sys.argv[1] == "check":
    sys.exit(check(sys.argv[2]))
else:
    sys.exit(__doc__)
