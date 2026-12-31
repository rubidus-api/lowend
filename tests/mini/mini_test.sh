#!/bin/sh
# mini_test.sh - the test front end's programs give their written answers, under lowend run
# and as executables.
# Usage: sh tests/mini/mini_test.sh <lowend> <mini> <rt_min.o> <rt_start.s> <work dir>
# Each tests/mini/*.mini is compiled by the front end (mini.c) to .gir, checked by lowend check
# and run by lowend run with each "#> ARGS => WANT" line it holds; WANT is the printed result,
# or "exit N: TEXT" for a trap (exit status N, "lowend: TEXT" on stderr). The answers were
# worked out apart from lowend. Then, under each pair of assembler (GNU as, llvm-mc) and
# linker (GNU ld, lld), lowend build makes an executable of @main of each program and every
# line is checked again against it, stdout, stderr and status byte for byte. Without an
# x86-64 host and the four tools, the executables are skipped and said so. Also checks that
# the front end refuses wrong programs with the reason and line. A program that does not
# compile, build or answer is a failure, never skipped.
# TARGET=aarch64 in the environment: only the executables, built for aarch64 Linux with the
# cross binutils and run under qemu-aarch64 with the cross libc; the rest knows no target.
# TARGET=x86-64-windows: the same, run under wine.
# LIBC=none: the executables alone, of any target, without libc and the test runtime.
set -u
tool=${1:?usage: mini_test.sh <lowend> <mini> <rt_min.o> <rt_start.s> <work dir>}
mini=${2:?}; rtmin=${3:?}; rtstart=${4:?}; dir=${5:?}
target=${TARGET:-x86-64} without= # --libc none
[ -z "${LIBC:-}" ] || without="--libc $LIBC"
gas=as gld=ld triple=x86_64-linux-gnu emu='' tools='as llvm-mc ld ld.lld'
if [ "$target" = aarch64 ]; then
    gas=aarch64-linux-gnu-as gld=aarch64-linux-gnu-ld triple=aarch64-linux-gnu
    emu='qemu-aarch64 -L /usr/aarch64-linux-gnu' tools="$gas llvm-mc $gld ld.lld qemu-aarch64"
elif [ "$target" = x86-64-windows ]; then # with lowend's own runtime
    gas=x86_64-w64-mingw32-as gld=x86_64-w64-mingw32-ld emu='sh tests/wine.sh --' tools="$gas llvm-mc $gld ld.lld wine"
fi
mkdir -p "$dir"
fail=0; progs=0; runs=0; native=0
say() { printf 'mini_test: %s\n' "$*"; }

# runs "$@", for 10 seconds of the CPU at most, and checks it against <want>
answers() { # <label> <want> <command...>
    label=$1; want=$2; shift 2
    (ulimit -t 10; exec "$@") >"$dir/out" 2>"$dir/err"; rc=$?
    case "$want" in
    'exit '*) code=${want#exit }; code=${code%%:*}; text=${want#exit "$code": }
              ok=0; [ "$rc" = "$code" ] && [ ! -s "$dir/out" ] && [ "$(cat "$dir/err")" = "lowend: $text" ] && ok=1 ;;
    *)        ok=0; [ "$rc" = 0 ] && [ "$(cat "$dir/out")" = "$want" ] && [ ! -s "$dir/err" ] && ok=1 ;;
    esac
    [ "$ok" = 1 ] || {
        say "FAIL $label: exit $rc, want '$want'; printed:"; cat "$dir/out" "$dir/err"; fail=1
        [ -z "${LOWEND_FIRST_FAILURE:-}" ] || exit 1
    }
}

# the "#> ARGS => WANT" lines of a program, one per line as "ARGS|WANT"
lines() { sed -n 's/^#> \(.*\) => \(.*\)$/\1|\2/p' "$1"; }

for f in tests/mini/*.mini; do
    b=${f##*/}; b=${b%.mini}
    if ! "$mini" "$f" "$dir/$b.gir" 2>"$dir/err"; then say "FAIL $f does not compile:"; cat "$dir/err"; fail=1; continue; fi
    if ! "$tool" check "$dir/$b.gir" 2>"$dir/err"; then say "FAIL $b.gir does not check:"; cat "$dir/err"; fail=1; continue; fi
    progs=$((progs + 1))
    lines "$f" >"$dir/$b.lines"
    [ -s "$dir/$b.lines" ] || { say "FAIL $f has no '#> ARGS => WANT' line"; fail=1; }
    [ "$target$without" = x86-64 ] || { runs=$((runs + $(wc -l <"$dir/$b.lines"))); continue; }
    while IFS="|" read -r args want; do
        runs=$((runs + 1))
        # shellcheck disable=SC2086 # the arguments are words
        answers "lowend run $b $args" "$want" "$tool" run "$dir/$b.gir" @main $args
    done <"$dir/$b.lines"
    # Verify -O1 produces valid, idempotent G-IR matching every expected answer
    if ! "$tool" opt "$dir/$b.gir" -o "$dir/$b.opt.gir" 2>"$dir/err"; then say "FAIL opt $b.gir:"; cat "$dir/err"; fail=1; continue; fi
    if ! "$tool" check "$dir/$b.opt.gir" 2>"$dir/err"; then say "FAIL check $b.opt.gir:"; cat "$dir/err"; fail=1; continue; fi
    if ! "$tool" opt "$dir/$b.opt.gir" -o "$dir/$b.opt2.gir" 2>"$dir/err"; then say "FAIL opt2 $b.gir:"; cat "$dir/err"; fail=1; continue; fi
    cmp -s "$dir/$b.opt.gir" "$dir/$b.opt2.gir" || { say "FAIL opt is not idempotent on $b.gir"; fail=1; }
    while IFS="|" read -r args want; do
        # shellcheck disable=SC2086
        answers "lowend run -O1 $b $args" "$want" "$tool" run "$dir/$b.opt.gir" @main $args
    done <"$dir/$b.lines"
done

if [ "$target$without" = x86-64 ]; then # to the end of the refusals
# -O1 against the front end's text, proved for every input
if python3 -c 'import z3' 2>/dev/null; then
    for b in insertion matmul bubble lcs queens knapsack; do echo $b; done >"$dir/provable" # the slowest first
    for f in tests/mini/*.mini; do b=${f##*/}; echo "${b%.mini}"; done | grep -vxF -f "$dir/provable" >"$dir/rest"
    cat "$dir/rest" >>"$dir/provable"
    # shellcheck disable=SC2016 # the inner shell expands them
    xargs -P 4 -n 1 sh -c '
        same() { python3 tests/gir_tv.py verify "$1" "$2" --timeout-ms 20000 --require-z3; }
        same "$0/$2.gir" "$0/$2.opt.gir" >"$0/$2.tv" 2>&1 && exit 0
        # a function copied into itself and then asked before its calls: one after the other
        "$1" opt --no-pass ask "$0/$2.gir" -o "$0/$2.unasked.gir" && ! cmp -s "$0/$2.unasked.gir" "$0/$2.opt.gir" &&
            same "$0/$2.gir" "$0/$2.unasked.gir" >>"$0/$2.tv" 2>&1 && same "$0/$2.unasked.gir" "$0/$2.opt.gir" >>"$0/$2.tv" 2>&1 && exit 0
        # slots that became parameters, checks that are gone and products that became sums at once: by the texts between
        only=; for p in merge aegraph mem loads checks divc inline sets skip fill count strength short ask late facts; do only="$only --no-pass $p"; done
        "$1" opt --no-pass strength --no-pass order "$0/$2.gir" -o "$0/$2.mid.gir" && "$1" opt $only "$0/$2.mid.gir" -o "$0/$2.less.gir" &&
            same "$0/$2.gir" "$0/$2.mid.gir" >>"$0/$2.tv" 2>&1 &&
            python3 tests/gir_tv.py check-gone "$0/$2.mid.gir" "$0/$2.less.gir" --timeout-ms 20000 --require-z3 >>"$0/$2.tv" 2>&1 &&
            same "$0/$2.less.gir" "$0/$2.opt.gir" >>"$0/$2.tv" 2>&1 && exit 0
        echo "mini_test: FAIL not proved: $2"; cut -c1-300 "$0/$2.tv"; exit 1' "$dir" "$tool" <"$dir/provable" &&
        say "-O1 proved equal for $(wc -l <"$dir/provable" | tr -d ' ') of $progs programs" || fail=1
    python3 tests/tv_break.py "$tool" "$dir" || fail=1
else
    say "proofs of -O1 skipped (no z3)"
fi

# wrong programs: refused with the line and the reason
refuses() { # <reason as printed> <program>
    printf '%s\n' "$2" >"$dir/bad.mini"
    if "$mini" "$dir/bad.mini" "$dir/bad.gir" 2>"$dir/err"; then say "FAIL accepted: $2"; fail=1
    elif [ "$(cat "$dir/err")" != "$1" ]; then say "FAIL '$2' said:"; cat "$dir/err"; say "want: $1"; fail=1; fi
}
refuses "bad.mini:2: no variable 'y'" "fn main(x) {
  return y; }"
refuses "bad.mini:1: 'x' used before its declaration" "fn main() { x = 1; var x; }"
refuses "bad.mini:1: 'break' outside a loop" "fn main() { break; }"
refuses "bad.mini:1: an array is declared in its function's own block" "fn main() { if 1 { var a[3]; } }"
refuses "bad.mini:1: 'f' takes 1 arguments" "fn f(a) { } fn main() { return f(1, 2); }"
refuses "bad.mini:1: no function 'g'" "fn main() { return g(); }"
refuses "bad.mini:1: 'a' is an array" "fn main() { var a[2]; return a; }"
refuses "bad.mini:1: 'a' is not an array" "fn main() { var a; return len(a); }"
refuses "bad.mini:1: this statement is never reached" "fn main() { return 1; return 2; }"
refuses "bad.mini:1: a second 'a' in this function" "fn main(a) { var a; }"
refuses "bad.mini:1: number too large" "fn main() { return 9223372036854775809; }"
fi

if [ "$(uname -m)" != x86_64 ]; then say "executables skipped (not an x86-64 host)"; skip=1
else
    skip=0
    for t in $tools; do command -v "$t" >/dev/null 2>&1 || { say "executables skipped (no $t)"; skip=1; break; }; done
fi
# the executables of one pair: its count of runs in $dir/$A+$L/runs, its failures as its status
pair() { # <assembler> <linker>
    A=$1; L=$2; p="$dir/$A+$L"; fail=0; native=0
    mkdir -p "$p"
    rt="$p/rt_start.o $rtmin"
    if [ "$target" = x86-64-windows ] || [ -n "$without" ]; then rt=
    elif [ "$A" = "$gas" ]; then $gas -o "$p/rt_start.o" "$rtstart"
    else llvm-mc -triple=$triple -filetype=obj -o "$p/rt_start.o" "$rtstart"; fi
    export LOWEND_AS=$A LOWEND_LD=$L
    from=$dir; dir=$p # its own out and err
    for f in tests/mini/*.mini; do
        b=${f##*/}; b=${b%.mini}
        [ -s "$from/$b.lines" ] || continue
        # shellcheck disable=SC2086 # the runtime's objects, or none
        if ! "$tool" build --target "$target" $without -O0 "$from/$b.gir" @main -o "$p/$b" $rt >/dev/null 2>"$dir/err"; then
            say "FAIL build -O0 $b ($A+$L):"; cat "$dir/err"; fail=1; continue
        fi
        # shellcheck disable=SC2086
        if ! "$tool" build --target "$target" $without -O1 "$from/$b.gir" @main -o "$p/$b.O1" $rt >/dev/null 2>"$dir/err"; then
            say "FAIL build -O1 $b ($A+$L):"; cat "$dir/err"; fail=1; continue
        fi
        while IFS="|" read -r args want; do
            native=$((native + 2))
            # shellcheck disable=SC2086
            answers "$A+$L $b $args" "$want" $emu "$p/$b" $args
            # shellcheck disable=SC2086
            answers "$A+$L -O1 $b $args" "$want" $emu "$p/$b.O1" $args
        done <"$from/$b.lines"
    done
    echo "$native" >"$p/runs"
    return "$fail"
}
if [ "$skip" = 0 ]; then
    pids=
    for A in $gas llvm-mc; do
        for L in $gld ld.lld; do
            rm -f "$dir/$A+$L/runs"
            pair "$A" "$L" &
            pids="$pids $!"
        done
    done
    for p in $pids; do wait "$p" || fail=1; done
    for A in $gas llvm-mc; do
        for L in $gld ld.lld; do native=$((native + $(cat "$dir/$A+$L/runs" 2>/dev/null || echo 0))); done
    done
fi

# no empty run: every program compiled, every line ran, under every pair
if [ "$progs" -lt 40 ]; then say "FAIL only $progs programs compiled (40 expected)"; fail=1; fi
if [ "$skip" = 0 ] && [ "$native" != $((runs * 8)) ]; then say "FAIL $native executable runs, want $((runs * 8))"; fail=1; fi
[ "$fail" = 0 ] || exit 1
if [ "$target$without" != x86-64 ]; then say "ok ($target${without:+ $without}: $progs programs, $native runs of executables under four pairs at -O0 and -O1)"; exit 0; fi
say "ok ($progs programs, $runs runs under lowend run, $native as executables under four pairs at -O0 and -O1, 11 refusals)"
