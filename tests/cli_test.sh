#!/bin/sh
# cli_test.sh - usage tests of the command-line tool: each command's output and exit status,
# on the golden text, on broken files and on wrong usage.
# Usage: sh tests/cli_test.sh <lowend>
set -u
tool=${1:?usage: cli_test.sh <lowend>}
golden=tests/golden/examples.gir
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lowend-cli.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM
fail=0
n=0

# expect <label> <status> <stdout> <stderr substring> -- <args...>
expect() {
    label=$1 want_rc=$2 want_out=$3 want_err=$4
    shift 5
    n=$((n + 1))
    "$tool" "$@" >"$tmp/out" 2>"$tmp/err"
    rc=$?
    out=$(cat "$tmp/out")
    if [ "$rc" != "$want_rc" ]; then
        printf 'cli_test: FAIL %s: exit %s, want %s\n' "$label" "$rc" "$want_rc"; cat "$tmp/err"; fail=1
    elif [ "$want_out" != "-" ] && [ "$out" != "$want_out" ]; then
        printf 'cli_test: FAIL %s: printed\n%s\nwant\n%s\n' "$label" "$out" "$want_out"; fail=1
    elif [ -n "$want_err" ] && ! grep -qF -- "$want_err" "$tmp/err"; then
        printf 'cli_test: FAIL %s: stderr lacks "%s":\n' "$label" "$want_err"; cat "$tmp/err"; fail=1
    fi
}

nl='
'
# check
expect "check of the golden text" 0 "" "" -- check "$golden"
printf 'gir 1 ptrbits=64\n\nfunc @f(%%0: i64) -> (i64) {\n  %%1: i64 = add %%0, %%9\n  return %%1\n}\n' >"$tmp/undef.gir"
expect "check names the line and column of a reading error" 1 "" "undef.gir:4:" -- check "$tmp/undef.gir"
printf 'gir 1 ptrbits=64\n\nfunc @f(%%0: i64, %%1: i32) -> (i64) {\n  %%2: i64 = add %%0, %%1\n  return %%2\n}\n' >"$tmp/types.gir"
expect "check names the function and node of a broken rule" 1 "" "types.gir: @f: node 1 'add'" -- check "$tmp/types.gir"
expect "check of several files fails on the bad one" 1 "" "types.gir:" -- check "$golden" "$tmp/types.gir"
expect "check of a missing file" 2 "" "nothing.gir" -- check "$tmp/nothing.gir"

# fmt
"$tool" fmt "$golden" >"$tmp/fmt.gir" 2>/dev/null
n=$((n + 1))
cmp -s "$tmp/fmt.gir" "$golden" || { printf 'cli_test: FAIL fmt of the golden text is not the golden text\n'; fail=1; }
expect "fmt --check of the golden text" 0 "" "" -- fmt --check "$golden"
printf 'gir 1 ptrbits=64\n\nfunc @f(%%a: i64) -> (i64) {\n  return %%a  ; done\n}\n' >"$tmp/loose.gir"
expect "fmt --check of text written another way" 1 "" "not in canonical form" -- fmt --check "$tmp/loose.gir"
expect "fmt prints the canonical text" 0 "gir 1 ptrbits=64${nl}${nl}func @f(%0: i64) -> (i64) {${nl}  return %0${nl}}" "" -- fmt "$tmp/loose.gir"
expect "fmt of unreadable text" 1 "" "undef.gir:4:" -- fmt "$tmp/undef.gir"

# run
expect "run of a function with no arguments" 0 "168" "" -- run "$golden" @arith
expect "run with integer arguments, negative decimal and hex" 0 "-3" "" -- run "$golden" @div -7 0x0000000000000002
expect "run without the @" 0 "4" "" -- run "$golden" half 9
expect "run of a trap with a code exits with its exit value" 102 "" "trap 2: negative at down.gir:3" -- run "$golden" @down -1
expect "run of a trap without a code" 3 "" "'div.s' trapped (no trap code)" -- run "$golden" @div 7 0
expect "run with a float argument and a float trap" 0 "2" "" -- run "$golden" @fl 0x1p+3
expect "run of fcvt out of range" 3 "" "'fcvt.s' trapped" -- run "$golden" @fl 0x1p+70
expect "run stops on the step limit" 3 "" "ran out of steps" -- run --steps 10 "$golden" @down 1000
expect "run of a call to an extern" 3 "" "does not run" -- run "$golden" @calls 1
expect "run of a ptr parameter is refused" 2 "" "parameter 0 is ptr" -- run "$golden" @sum 0
expect "run with no step limit" 0 "0" "" -- run --steps 0 "$golden" @down 1000
expect "run with too many arguments" 2 "" "takes 2 argument(s), 3 given" -- run "$golden" @div 7 1 2
expect "run with too few arguments" 2 "" "takes 2 argument(s), 1 given" -- run "$golden" @div 7
expect "run with an argument out of range" 2 "" "argument 1 '0x100000000' is not an i32 value" -- run "$golden" @max 0x100000000 1
expect "run of an unknown function" 2 "" "no function @nope" -- run "$golden" @nope
printf 'gir 1 ptrbits=64\n\nfunc @m($0) -> (i64, st) {\n  %%1: ptr, $2 = slot $0 size=8 align=8\n  %%3: i64 = const 4\n  %%4: ptr = ptradd %%1, %%3\n  %%5: i64, $6 = load %%4, $2 align=1\n  return %%5, $6\n}\n' >"$tmp/oob.gir"
expect "run of a load past its slot" 3 "" "'load' broke the memory precondition: the bytes are not all inside the object" -- run "$tmp/oob.gir" @m
printf 'gir 1 ptrbits=64\nfile 0 "a/oob.low"\n\nfunc @m($0) -> (i64, st) {\n  %%1: ptr, $2 = slot $0 size=8 align=8\n  %%3: i64 = const 4\n  %%4: ptr = ptradd %%1, %%3\n  %%5: i64, $6 = load %%4, $2 align=1 !0:12345\n  return %%5, $6\n}\n' >"$tmp/oobl.gir"
expect "a memory break names its place" 3 "" "inside the object at a/oob.low:12345 in m" -- run "$tmp/oobl.gir" @m
printf 'gir 1 ptrbits=64\n\nfunc @two() -> (i1, f32, i128) {\n  %%0: i1 = const 1\n  %%1: f32 = const 0x1.8p+0\n  %%2: i128 = const -5\n  return %%0, %%1, %%2\n}\n' >"$tmp/res.gir"
expect "run prints each result in the canonical spelling" 0 "1${nl}0x1.8p+0${nl}-5" "" -- run "$tmp/res.gir" @two

# usage
expect "no command" 2 "" "usage:" --
expect "an unknown command" 2 "" "usage:" -- frob x
expect "fmt of two files" 2 "" "usage:" -- fmt a b
expect "a bad step count" 2 "" "usage:" -- run --steps -1 "$golden" @arith

# traps: the whole stderr line and the exit value, as tests/golden/traps.expect writes them
# (the same lines lower_test holds the trap records to)
tab=$(printf '\t')
while IFS=$tab read -r args want_rc want_text; do
    case $args in '#'*|'') continue ;; esac
    n=$((n + 1))
    # shellcheck disable=SC2086 # the arguments split on spaces
    "$tool" run tests/golden/traps.gir @traps $args >"$tmp/out" 2>"$tmp/err"
    rc=$?
    if [ "$rc" != "$want_rc" ] || [ "$(cat "$tmp/err")" != "lowend: $want_text" ]; then
        printf 'cli_test: FAIL trap of @traps %s: exit %s, stderr:\n' "$args" "$rc"; cat "$tmp/err"
        printf 'want exit %s and "lowend: %s"\n' "$want_rc" "$want_text"; fail=1
    fi
done < tests/golden/traps.expect

# asm: the whole module as x86-64 text, byte for byte the golden text; build's refusals that
# need no tool (tests/native_cli.sh builds and runs executables, under make test-native)
n=$((n + 1))
"$tool" asm -O0 tests/golden/asm.gir >"$tmp/a.s" 2>"$tmp/err" && cmp -s "$tmp/a.s" tests/golden/asm.s ||
    { printf 'cli_test: FAIL asm -O0 of tests/golden/asm.gir is not tests/golden/asm.s\n'; cat "$tmp/err"; fail=1; }
n=$((n + 1))
"$tool" asm -O0 tests/golden/traps.gir -o "$tmp/t.s" && cmp -s "$tmp/t.s" tests/golden/traps.s ||
    { printf 'cli_test: FAIL asm -O0 -o of tests/golden/traps.gir is not tests/golden/traps.s\n'; fail=1; }
# --no-places: the same as for a text without places, in what opt writes and in the assembly; no name is left
sed 's/ !\([0-9]*\):\([0-9]*\)\( @[a-z]*\)\{0,1\}$//; /^file /d' tests/golden/traps.gir >"$tmp/bare.gir"
for c in "opt" "opt -O0" "asm" "asm -O0" "asm --target aarch64" "asm --target x86-64-windows"; do
    n=$((n + 1))
    "$tool" $c --no-places tests/golden/traps.gir >"$tmp/np" 2>"$tmp/err" && "$tool" $c "$tmp/bare.gir" >"$tmp/bare" && cmp -s "$tmp/np" "$tmp/bare" &&
        ! grep -q 't\.low\|\.loc\|!0:' "$tmp/np" && ! "$tool" $c tests/golden/traps.gir | cmp -s - "$tmp/np" ||
        { printf 'cli_test: FAIL %s --no-places is not %s of the text without places\n' "$c" "$c"; cat "$tmp/err"; fail=1; }
done
expect "asm of a module with a function not compiled" 1 "" "unlowered.gir: @over: not compiled: a byval parameter aligned to more than 16 bytes" -- asm tests/golden/unlowered.gir
n=$((n + 1)) # without a level, asm optimises
"$tool" asm tests/golden/asm.gir >"$tmp/a.s" 2>"$tmp/err" && "$tool" asm -O1 tests/golden/asm.gir >"$tmp/a1.s" &&
    cmp -s "$tmp/a.s" "$tmp/a1.s" && ! cmp -s "$tmp/a.s" tests/golden/asm.s ||
    { printf 'cli_test: FAIL asm without a level is not asm -O1\n'; cat "$tmp/err"; fail=1; }
expect "asm of a module with atomics" 0 "-" "" -- asm "$golden"
n=$((n + 1))
grep -q '	lock cmpxchgq ' "$tmp/out" || { printf 'cli_test: FAIL asm of the golden text has no lock cmpxchgq\n'; fail=1; }
expect "asm of two files" 2 "" "usage:" -- asm a b
expect "build without -o" 2 "" "usage:" -- build tests/golden/native.gir @spell x y
expect "build of a missing function" 2 "" "no function @nosuch" -- build tests/golden/native.gir @nosuch -o "$tmp/x" "$tmp/r.o"
printf 'gir 1 ptrbits=64\ntrap 1 "end" exit=1\n\nfunc @ends($s) -> () {\n  trap $s code=1\n}\n' >"$tmp/ends.gir"
expect "build of a function that takes the state token and gives none" 1 "" "@ends: no entry: it takes a state token and gives none" -- build "$tmp/ends.gir" @ends -o "$tmp/x"

# opt and optimisation flags on asm/build
"$tool" opt "$golden" >"$tmp/opt.gir" 2>"$tmp/err"
n=$((n + 1))
"$tool" check "$tmp/opt.gir" 2>"$tmp/err" || { printf 'cli_test: FAIL opt of the golden text does not verify\n'; cat "$tmp/err"; fail=1; }
"$tool" opt "$tmp/opt.gir" >"$tmp/opt2.gir" 2>"$tmp/err"
n=$((n + 1))
cmp -s "$tmp/opt.gir" "$tmp/opt2.gir" || { printf 'cli_test: FAIL opt is not idempotent on the golden text\n'; diff -u "$tmp/opt.gir" "$tmp/opt2.gir" | head -n 20; fail=1; }
"$tool" opt -O0 "$golden" -o "$tmp/opt0.gir" 2>"$tmp/err"
n=$((n + 1))
cmp -s "$tmp/opt0.gir" "$golden" || { printf 'cli_test: FAIL opt -O0 -o of the golden text differs\n'; cat "$tmp/err"; fail=1; }
expect "opt refuses an unknown --no-pass" 2 "" "unknown pass 'nosuch'" -- opt --no-pass nosuch "$golden"
expect "asm refuses an unknown --no-pass" 2 "" "unknown pass 'nosuch'" -- asm --no-pass nosuch tests/golden/asm.gir
"$tool" asm -O0 tests/golden/asm.gir >"$tmp/a0.s" 2>"$tmp/err"
n=$((n + 1))
cmp -s "$tmp/a0.s" tests/golden/asm.s || { printf 'cli_test: FAIL asm -O0 differs from tests/golden/asm.s\n'; fail=1; }
"$tool" asm -O1 --no-pass merge --no-pass aegraph --no-pass mem --no-pass loads --no-pass skip --no-pass short --no-pass ask --no-pass fill --no-pass count --no-pass strength --no-pass literal --no-pass seek --no-pass words --no-pass lanes --no-pass walk --no-pass late --no-pass checks --no-pass order --no-pass sets --no-pass apart --no-pass divc --no-pass inline --no-pass isel --no-pass layout --no-pass unused tests/golden/asm.gir >"$tmp/a1.s" 2>"$tmp/err"
n=$((n + 1))
cmp -s "$tmp/a1.s" tests/golden/asm.s || { printf 'cli_test: FAIL asm -O1 with every pass off differs from tests/golden/asm.s\n'; fail=1; }
"$tool" asm -O1 --no-pass merge --no-pass aegraph --no-pass mem --no-pass loads --no-pass skip --no-pass short --no-pass ask --no-pass fill --no-pass count --no-pass strength --no-pass literal --no-pass seek --no-pass words --no-pass lanes --no-pass walk --no-pass late --no-pass checks --no-pass order --no-pass sets --no-pass apart --no-pass divc --no-pass inline --no-pass layout tests/golden/isel.gir >"$tmp/isel.s" 2>"$tmp/err"
n=$((n + 1))
cmp -s "$tmp/isel.s" tests/golden/isel.s || { printf 'cli_test: FAIL instruction selection differs from tests/golden/isel.s\n'; diff -u tests/golden/isel.s "$tmp/isel.s" | head -n 30; fail=1; }
"$tool" asm -O1 --no-pass merge --no-pass aegraph --no-pass mem --no-pass loads --no-pass skip --no-pass short --no-pass ask --no-pass fill --no-pass count --no-pass strength --no-pass literal --no-pass seek --no-pass words --no-pass lanes --no-pass walk --no-pass late --no-pass checks --no-pass order --no-pass sets --no-pass apart --no-pass divc --no-pass inline tests/golden/layout.gir >"$tmp/layout.s" 2>"$tmp/err"
n=$((n + 1))
cmp -s "$tmp/layout.s" tests/golden/layout.s || { printf 'cli_test: FAIL block layout differs from tests/golden/layout.s\n'; diff -u tests/golden/layout.s "$tmp/layout.s" | head -n 30; fail=1; }
# a loop of one block over rows of 16 bytes begins on a 32-byte boundary on x86-64; one over single numbers does not
for w in "v2xi64 16" "i64 8"; do
    ty=${w% *}
    printf 'gir 1 ptrbits=64\nfunc @f(%%p: ptr, %%n: i64, $s) -> (st) export {\n%%z: i64 = const 0\n%%k: i64 = const %s\n%%u: %s, $0 = load %%p, $s align=1\n%%t: %s = add %%u, %%u\n$3 = store %%p, %%t, $0 align=1\n$r = loop (%%i: i64 = %%z, $l = $3) {\n%%a: ptr = ptradd %%p, %%i\n%%v: %s, $1 = load %%a, $l align=1\n%%w: %s = add %%v, %%v\n$2 = store %%a, %%w, $1 align=1\n%%j: i64 = add %%i, %%k\n%%c: i1 = icmp.uge %%j, %%n\nif %%c {\nexit 1, $2\n} else {\nyield\n}\nnext %%j, $2\n}\nreturn $r\n}\n' "${w#* }" "$ty" "$ty" "$ty" "$ty" >"$tmp/rows.gir"
    for c in "x86-64 1" "x86-64-windows 1" "aarch64 0" "x86-64 0 --no-pass layout"; do
        set -- $c; to=$1 want=$2; shift 2
        [ "$ty" = i64 ] && want=0
        n=$((n + 1))
        "$tool" asm --target "$to" "$@" "$tmp/rows.gir" >"$tmp/rows.s" 2>"$tmp/err" || { printf 'cli_test: FAIL rows of %s for %s\n' "$ty" "$to"; cat "$tmp/err"; fail=1; }
        got=$(grep -A1 'p2align 5, 0x90' "$tmp/rows.s" | grep -c '^\.L.*:$')
        [ "$got" = "$want" ] || { printf 'cli_test: FAIL %s loops over %s aligned for %s %s, want %s\n' "$got" "$ty" "$to" "$*" "$want"; fail=1; }
    done
done
"$tool" opt --no-pass merge --no-pass aegraph --no-pass mem --no-pass loads --no-pass skip --no-pass short --no-pass ask --no-pass fill --no-pass count --no-pass strength --no-pass literal --no-pass seek --no-pass words --no-pass lanes --no-pass walk --no-pass late --no-pass checks --no-pass order --no-pass sets --no-pass apart --no-pass facts tests/golden/inline.gir >"$tmp/inline.gir" 2>"$tmp/err"
n=$((n + 1))
cmp -s "$tmp/inline.gir" tests/golden/inline.out.gir || { printf 'cli_test: FAIL inlining differs from tests/golden/inline.out.gir\n'; diff -u tests/golden/inline.out.gir "$tmp/inline.gir" | head -n 30; fail=1; }
"$tool" opt --no-pass merge --no-pass aegraph --no-pass mem --no-pass loads --no-pass skip --no-pass checks --no-pass order --no-pass sets --no-pass apart --no-pass divc --no-pass inline tests/golden/short.gir >"$tmp/short.gir" 2>"$tmp/err"
n=$((n + 1))
cmp -s "$tmp/short.gir" tests/golden/short.out.gir || { printf 'cli_test: FAIL joining ifs differs from tests/golden/short.out.gir\n'; diff -u tests/golden/short.out.gir "$tmp/short.gir" | head -n 30; fail=1; }
funcs() { "$tool" asm "$@" 2>"$tmp/err" | grep -oE '^[a-z]+:' | tr -d '\n'; }
kept() { # <label> <want> <asm args...>: the functions in the text
    label=$1; want=$2; shift 2; n=$((n + 1)); got=$(funcs "$@")
    [ "$got" = "$want" ] || { printf 'cli_test: FAIL %s: kept %s, want %s\n' "$label" "$got" "$want"; fail=1; }
}
"$tool" opt tests/golden/walk.gir >"$tmp/w.gir" 2>"$tmp/err"; "$tool" asm -O1 tests/golden/walk.gir >"$tmp/w.s" 2>>"$tmp/err"
n=$((n + 1)) # the example the architecture document walks through, every -O1 pass on
cmp -s "$tmp/w.gir" tests/golden/walk.opt.gir && cmp -s "$tmp/w.s" tests/golden/walk.s || { printf 'cli_test: FAIL the walked example differs from tests/golden/walk.{opt.gir,s}\n'; diff -u tests/golden/walk.s "$tmp/w.s" | head -n 30; fail=1; }
kept "asm -O1 leaves out unused functions" "cb:called:tailed:shown:" -O1 --no-pass inline tests/golden/unused.gir
kept "asm -O1 after inlining" "cb:shown:" -O1 tests/golden/unused.gir
kept "asm -O0 keeps every function" "cb:called:tailed:shown:dead:deader:lonely:" -O0 tests/golden/unused.gir
sed 's/ export {/ {/' tests/golden/unused.gir >"$tmp/noexport.gir"
kept "asm -O1 of a module that exports nothing" "cb:called:tailed:shown:dead:deader:lonely:" -O1 "$tmp/noexport.gir"
# --drops: a line for each check the passes left out, and only those
cat >"$tmp/twice.gir" <<'EOF'
gir 1 ptrbits=64
trap 1 "one" exit=1
trap 2 "two" exit=2
func @f(%c: i1, $s) -> (st) {
  $1 = trapif %c, $s code=1
  $2 = trapif %c, $1 code=2
  return $2
}
EOF
drops() { # <label> <want> <arg...>
    label=$1; want=$2; shift 2; n=$((n + 1))
    "$tool" "$@" >/dev/null 2>"$tmp/err" && [ "$(cat "$tmp/drops")" = "$want" ] || {
        echo "cli_test: FAIL $label"; cat "$tmp/drops" "$tmp/err"; fail=1; }
}
said='drop: @f trapif code=2: the same condition has passed the trapif'
drops "opt --drops" "$said" opt --drops "$tmp/drops" "$tmp/twice.gir"
drops "asm -O1 --drops" "$said" asm -O1 --drops "$tmp/drops" "$tmp/twice.gir"
drops "opt --drops without the pass" "" opt --no-pass checks --no-pass order --no-pass sets --no-pass apart --drops "$tmp/drops" "$tmp/twice.gir"
cat >"$tmp/fact.gir" <<'EOF'
gir 1 ptrbits=64
trap 1 "one" exit=1
func @f(%i: i8, $s) -> (i8, st) {
  %k: i8 = const 5
  fact %i lo=-5 hi=5 cert=8
  %c: i1 = icmp.sgt %i, %k
  $1 = trapif %c, $s code=1
  return %i, $1
}
EOF
drops "opt --drops names the proof" "drop: @f trapif code=1: its condition is 0 by what is proved of its operands cert=8" \
    opt --drops "$tmp/drops" "$tmp/fact.gir"
expect "a fact that is false" 3 "" "lowend: the fact with cert=8 is false" -- run "$tmp/fact.gir" @f 6
expect "--drops without a file" 2 "" "usage:" -- opt --drops
expect "asm for a target lowend does not know" 2 "" "unknown target 'vax' (x86-64, aarch64, x86-64-windows)" -- asm --target vax tests/golden/asm.gir
expect "opt takes no target" 2 "" "usage:" -- opt --target aarch64 "$golden"
n=$((n + 1))
"$tool" asm tests/golden/asm.gir >"$tmp/d.s" && "$tool" asm --target x86-64 tests/golden/asm.gir | cmp -s - "$tmp/d.s" ||
    { printf 'cli_test: FAIL the default target is not x86-64\n'; fail=1; }
printf 'gir 1 ptrbits=64\n\nextern @g(i32, st) -> (i32, i32, st)\n\nfunc @f(%%0: i32, $1) -> (i32, i32, st) {\n  %%2: i32, %%3: i32, $4 = call @g(%%0, $1)\n  return %%2, %%3, $4\n}\n' >"$tmp/two.gir"
expect "aarch64 refuses two results of C in one register" 1 "" "@f: not compiled: a call to C with two results that share one register" -- asm --target aarch64 "$tmp/two.gir"
printf 'gir 1 ptrbits=64\n\nfunc @f(%%0: i64, $1) -> (st) {\n  tailcall @g(%%0, %%0, %%0, %%0, %%0, %%0, %%0, %%0, %%0, $1)\n}\n\nfunc @g(%%0: i64, %%1: i64, %%2: i64, %%3: i64, %%4: i64, %%5: i64, %%6: i64, %%7: i64, %%8: i64, $9) -> (st) {\n  return $9\n}\n' >"$tmp/tail.gir"
expect "aarch64 refuses a tail call with no room for its arguments" 1 "" "@f: not compiled: a tail call passing more on the stack" -- asm -O0 --target aarch64 "$tmp/tail.gir"
expect "opt has no layout pass" 2 "" "unknown pass 'layout'" -- opt --no-pass layout "$golden"
expect "opt has no isel pass" 2 "" "unknown pass 'isel'" -- opt --no-pass isel "$golden"
expect "asm -O1 succeeds" 0 "-" "" -- asm -O1 tests/golden/asm.gir
expect "asm --preserve-none succeeds" 0 "-" "" -- asm --preserve-none tests/golden/asm.gir

# a message with a zero byte: written whole, the place after it too
n=$((n + 1))
printf 'gir 1 ptrbits=64\ntrap 7 "a\\x00b" exit=9\nfile 0 "z.low"\n\nfunc @f($0) -> (st) {\n  trap $0 code=7 !0:4\n}\n' >"$tmp/z.gir"
"$tool" run "$tmp/z.gir" @f 2>"$tmp/err" >/dev/null
rc=$?
printf 'lowend: trap 7: a\000b at z.low:4 in f\n' >"$tmp/want"
if [ "$rc" != 9 ] || ! cmp -s "$tmp/err" "$tmp/want"; then
    printf 'cli_test: FAIL a trap message with a zero byte: exit %s, stderr:\n' "$rc"; od -c "$tmp/err"; fail=1
fi

# a trap in a function that was inlined says the function it was written in, in canonical text too
printf 'gir 1 ptrbits=64\ntrap 7 "seven" exit=9\nfile 0 "in.low"\n\nfunc @callee(%%0: i1, $1) -> (st) {\n  $2 = trapif %%0, $1 code=7 !0:4\n  return $2 !0:5\n}\n\nfunc @f(%%0: i1, $1) -> (st) export {\n  $2 = call @callee(%%0, $1) !0:9\n  return $2 !0:10\n}\n' >"$tmp/inl.gir"
"$tool" opt "$tmp/inl.gir" -o "$tmp/inl2.gir"
expect "inlining keeps the function of a place" 9 "" "trap 7: seven at in.low:4 in callee" -- run "$tmp/inl2.gir" @f 1
expect "the text names that function" 0 "$("$tool" fmt "$tmp/inl.gir" | sed "/^func @f/,\$d")${nl}${nl}func @f(%0: i1, \$1) -> (st) export {${nl}  !0:4 @callee${nl}  \$2 = trapif %0, \$1 code=7${nl}  !0:10${nl}  return \$2${nl}}" "" -- fmt "$tmp/inl2.gir"

# values each used twice by the next: as many ways through them as 2^80, and one look at each is enough
awk 'BEGIN { print "gir 1 ptrbits=64\n\nfunc @f(%a: i64, %b: i64, $s) -> (i64, st) {\n  %v0: i64 = add %a, %b"
    for (i = 1; i <= 80; i++) printf "  %%x%d: i64 = xor %%v%d, %%b\n  %%v%d: i64 = mul %%x%d, %%v%d\n", i, i - 1, i, i, i - 1
    print "  return %v80, $s\n}" }' >"$tmp/twice.gir"
(ulimit -t 10; exec "$tool" opt "$tmp/twice.gir") >"$tmp/twice.out" 2>"$tmp/err" && [ "$(grep -c ' = mul ' "$tmp/twice.out")" = 80 ] ||
    { printf 'cli_test: FAIL opt of values used twice each: too long, or not all there\n'; fail=1; }

# twenty values that are mixed round and round, more than there are registers: what a register still has is
# not read back from the stack, over the end of a block too, and a value is put away only when it is read
awk 'BEGIN { print "gir 1 ptrbits=64\n\nfunc @f(%a: i64, %b: i64, %q: i1, $s) -> (i64, st) export {\n  %v0: i64 = add %a, %b"
    for (i = 1; i < 20; i++) printf "  %%v%d: i64 = mul %%v%d, %%b\n", i, i - 1
    n = 20
    for (i = 0; i < 20; i++) c[i] = "%v" i
    for (r = 0; r < 60; r++) {
        i = r % 20; j = (r * 7 + 3) % 20
        printf "  %%v%d: i64 = add %s, %s\n  %%v%d: i64 = xor %s, %%v%d\n", n, c[i], c[j], n + 1, c[(r + 5) % 20], n
        c[i] = "%v" n; c[(r + 5) % 20] = "%v" (n + 1); n += 2
        if (r % 9 == 4) { printf "  %%v%d: i64 = if %%q {\n    %%w%d: i64 = mul %%v%d, %%b\n    yield %%w%d\n  } else {\n    yield %%v%d\n  }\n", n, n, n - 1, n, n - 2; c[i] = "%v" n; n++ }
    }
    p = c[0]
    for (i = 1; i < 20; i++) { printf "  %%z%d: i64 = xor %s, %s\n", i, p, c[i]; p = "%z" i }
    print "  return " p ", $s\n}" }' >"$tmp/many.gir"
"$tool" asm "$tmp/many.gir" >"$tmp/many.s" 2>"$tmp/err"
n=$((n + 1))
awk '/^\tmov[a-z]* %[a-z0-9]*, -[0-9]*\(%rbp\)$/ { puts++; put[$3]; last = $3; next }
    /^\t/ && match($0, /-[0-9]+\(%rbp\)/) { gets++; at = substr($0, RSTART, RLENGTH); got[at]; if (at == last) twice++ }
    { last = "" }
    END { for (at in put) if (!(at in got)) unread++
          printf "%d put away, %d read, %d of them at once, %d never read\n", puts, gets, twice, unread
          exit !(puts > 20 && gets < 100 && twice < 6 && !unread) }' "$tmp/many.s" >"$tmp/many.txt" ||
    { printf 'cli_test: FAIL twenty values in fewer registers: %s\n' "$(cat "$tmp/many.txt")"; fail=1; }

# An address is folded into what an arm reads and writes, the scale too; not into a loop, where it would hold two registers.
cat >"$tmp/near.gir" <<'EOF'
gir 1 ptrbits=64
func @near(%p: ptr, %q: ptr, %i: i64, $s) -> (i64, st) export {
  %three: i64 = const 3
  %ten: i64 = const 10
  %o: i64 = shl %i, %three
  %a: ptr = ptradd %p, %o
  %b: ptr = ptradd %q, %o
  %v: i64, $1 = load %a, $s align=8
  %c: i1 = icmp.ult %v, %ten
  $2 = if %c {
    $3 = store %b, %i, $1 align=8
    $4 = store %a, %ten, $3 align=8
    yield $4
  } else {
    yield $1
  }
  return %v, $2
}
func @far(%p: ptr, %i: i64, %n: i64, $s) -> (i64, st) export {
  %three: i64 = const 3
  %one: i64 = const 1
  %zero: i64 = const 0
  %o: i64 = shl %i, %three
  %a: ptr = ptradd %p, %o
  %r: i64, $1 = loop (%k: i64 = %zero, $l = $s) {
    %v: i64, $2 = load %a, $l align=8 volatile
    %j: i64 = add %k, %one
    %c: i1 = icmp.uge %j, %n
    if %c {
      exit 1, %v, $2
    } else {
      yield
    }
    next %j, $2
  }
  return %r, $1
}
EOF
"$tool" asm -O1 "$tmp/near.gir" >"$tmp/near.s" 2>"$tmp/err"
n=$((n + 1))
[ "$(sed '/^far:/,$d' "$tmp/near.s" | grep -c ',8)')" = 3 ] && [ "$(sed '1,/^far:/d' "$tmp/near.s" | grep -c 'movq (%r[a-z0-9]*), ')" = 1 ] ||
    { printf 'cli_test: FAIL an address where it is used\n'; cat "$tmp/err" "$tmp/near.s"; fail=1; }

if [ "$fail" = 0 ]; then
    printf 'cli_test: ok (%d uses)\n' "$n"
else
    exit 1
fi
