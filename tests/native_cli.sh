#!/bin/sh
# native_cli.sh - executables `lowend build` makes give `lowend run`'s answers.
# Usage: sh tests/native_cli.sh <lowend> <rt_min.o> <rt_start.s> <rt_c.s> <work dir>
# Under each pair of assembler (GNU as, llvm-mc) and linker (GNU ld, lld), builds functions
# of tests/golden/{traps,native,asm}.gir with the test runtime and checks, against
# `lowend run` with the same arguments, stdout, stderr and the exit status byte for byte; the
# trap lines of tests/golden/traps.expect also against that file. Checks that a built
# module exports __lw_entry and __lw_entry_sig only (its @main stays local beside the runtime's
# main), that gdb's backtrace from __lw_trap reads the frames through lowend's code
# (tests/golden/traps.bt), and the refusals of build. lowend calls C (tests/golden/native_c.gir
# against tests/rt/rt_c.s, functions written in assembly so that no C compiler's habit hides
# a caller's mistake): narrow arguments widened as each extern says, narrow results with
# dirty upper bits cleaned whether called by name or through an address, the stack aligned
# on entry, values kept across a callee that overwrites every register it may; the
# answers are written here, since lowend run does not call externs. C calls lowend
# (tests/golden/native_export.gir): functions marked export, called by their prototypes from
# C built by gcc and by clang (tests/rt/rt_export.c) and from assembly (tests/rt/rt_export.s: dirty upper bits,
# callee-saved registers kept, the stack aligned in the callee), and global in the executable.
# Atomics against lowend run and under threads (tests/rt/rt_threads.c); 128-bit integers against
# lowend run and C's __int128 (tests/golden/native_wide.gir, tests/rt/rt_wide.c). Without an x86-64 host and the four
# tools it says it skipped; gdb is skipped only when it cannot run a program at all.
set -u
level=${LEVEL:--O1} # the level everything is built at, where a test does not say its own
tool=${1:?usage: native_cli.sh <lowend> <rt_min.o> <rt_start.s> <rt_c.s> <work dir>}
rtmin=${2:?}; rtstart=${3:?}; rtc=${4:?}; dir=${5:?}
mkdir -p "$dir"
fail=0; n=0
nl='
'
say() { printf 'native_cli: %s\n' "$*"; }
if [ "$(uname -m)" != x86_64 ]; then say "skipped (not an x86-64 host)"; exit 0; fi
for t in as llvm-mc ld ld.lld readelf; do
    command -v "$t" >/dev/null 2>&1 || { say "skipped (no $t)"; exit 0; }
done

scratch=$dir
# runs "$exe ARGS" and "lowend run FILE @F ARGS"; both outputs and statuses must agree, a NaN
# printed any way (-nan, nan:0x...) read as nan on both sides (G-IR leaves its bits open)
nans() { sed -E 's/-?nan(:0x[0-9a-f]+)?/nan/g' "$1" >"$1.n" && mv "$1.n" "$1"; }
same() { # <label> <exe> <file> <@f> [args...]
    label=$1; exe=$2; file=$3; f=$4; shift 4
    n=$((n + 1))
    "$exe" "$@" >"$scratch/x.out" 2>"$scratch/x.err"; xr=$?
    "$tool" run "$file" "$f" "$@" >"$scratch/r.out" 2>"$scratch/r.err"; rr=$?
    nans "$scratch/x.out"; nans "$scratch/r.out"
    if [ "$xr" != "$rr" ] || ! cmp -s "$scratch/x.out" "$scratch/r.out" || ! cmp -s "$scratch/x.err" "$scratch/r.err"; then
        say "FAIL $label: $f $*: executable exit $xr, lowend run exit $rr"
        printf '  executable: '; cat "$scratch/x.out" "$scratch/x.err"; printf '  lowend run: '; cat "$scratch/r.out" "$scratch/r.err"
        fail=1
    fi
}

# runs "$exe ARGS"; it must exit 0 and print exactly <want>
wants() { # <label> <exe> <want> [args...]
    label=$1; exe=$2; want=$3; shift 3
    n=$((n + 1))
    got=$("$exe" "$@" 2>&1); rc=$?
    [ "$rc" = 0 ] && [ "$got" = "$want" ] || {
        say "FAIL $label: ${exe##*/} $*: exit $rc, printed:"; printf '%s\n' "$got"; say "want:"; printf '%s\n' "$want"; fail=1
    }
}

# the symbol "NAME BIND TYPE" is in the list; -O1 may have left a local function out, but then whole
has() { # <symbol> <list>
    grep -qx "$1" "$2" || { [ "$level" = -O1 ] && [ "${1#* }" = "LOCAL FUNC" ] && ! grep -q "^${1%% *} " "$2"; }
}

build() { # <pair dir> <file> <@f> <exe name> <assembler> <linker> [more objects...]
    out=$1/$4; bp=$1; bfile=$2; bf=$3; ban=$5; bln=$6; shift 6
    if ! "$tool" build "$level" "$bfile" "$bf" -o "$out" "$bp/rt_start.o" "$rtmin" "$@" >"$bp/b.out" 2>"$bp/b.err"; then
        say "FAIL build $bfile $bf ($bp):"; cat "$bp/b.err"; fail=1; return 1
    fi
    grep -q "^lowend: built $out with $ban [0-9]*\.[0-9]* (.*) and $bln [0-9]*\.[0-9]* (.*)$" "$bp/b.out" || {
        say "FAIL build $bf ($bp): no record of $ban and $bln:"; cat "$bp/b.out"; fail=1
    }
    [ ! -e "$out.lw.s" ] && [ ! -e "$out.lw.o" ] || { say "FAIL build $bf: left $out.lw.s or .lw.o"; fail=1; }
}

# lowend run of an exported function gives the answer C got from it
agrees() { # <label> <answer> <file> <@f> [args...]
    label=$1; want=$2; file=$3; f=$4; shift 4
    n=$((n + 1))
    ran=$("$tool" run "$file" "$f" "$@" 2>&1); rc=$?
    [ "$rc" = 0 ] && [ "$ran" = "$want" ] || { say "FAIL $label: lowend run $f $*: exit $rc, printed '$ran', C got '$want'"; fail=1; }
}

# C callers of lowend's exported functions, built by each C compiler there is
ccs=
for c in gcc clang; do
    if ! command -v "$c" >/dev/null 2>&1; then say "skipped C callers built by $c (no $c)"; continue; fi
    if "$c" -std=c11 -O2 -fPIE -fno-stack-protector -c tests/rt/rt_export.c -o "$dir/rt_export.$c.o"; then ccs="$ccs $c"
    else say "FAIL $c cannot build tests/rt/rt_export.c"; fail=1; fi
done

# threads that run lowend's atomics at once (tests/rt/rt_threads.c) and C functions taking
# and giving __int128 (tests/rt/rt_wide.c), built by the first C compiler
thr=; wid=
for c in $ccs; do
    if "$c" -std=c11 -O2 -fPIE -fno-stack-protector -c tests/rt/rt_threads.c -o "$dir/rt_threads.o"; then thr="$dir/rt_threads.o"
    else say "FAIL $c cannot build tests/rt/rt_threads.c"; fail=1; fi
    if "$c" -std=c11 -O2 -fPIE -fno-stack-protector -c tests/rt/rt_wide.c -o "$dir/rt_wide.o"; then wid="$dir/rt_wide.o"
    else say "FAIL $c cannot build tests/rt/rt_wide.c"; fail=1; fi
    break
done

# 400-shape SysV AMD64 C-interop suite (generated once, compiled per C compiler once)
sysv_ok=0
if command -v python3 >/dev/null 2>&1 && [ -n "$ccs" ]; then
    if python3 tests/sysv_gen.py "$dir/sysv.gir" "$dir/sysv.c" "$dir/sysv_asm.s"; then
        sysv_ok=1
        pids=
        for c in $ccs; do
            "$c" -std=c11 -O2 -fPIE -fno-stack-protector -c "$dir/sysv.c" -o "$dir/sysv.$c.o" &
            pids="$pids $!:$c"
        done
        for pc in $pids; do
            pid=${pc%:*}; c=${pc#*:}
            if ! wait "$pid"; then
                say "FAIL $c cannot build generated sysv.c"; fail=1; sysv_ok=0
            fi
        done
    else
        say "FAIL tests/sysv_gen.py failed"; fail=1
    fi
fi

run_pair() {
    A=$1; L=$2
    p="$dir/$A+$L"
    scratch=$p
    n=0; fail=0
    mkdir -p "$p"
    for _once in 1; do
        if [ "$A" = as ]; then
            an="GNU as"; as -o "$p/rt_start.o" "$rtstart"; as -o "$p/rt_c.o" "$rtc"; as -o "$p/rt_export.o" tests/rt/rt_export.s
            [ "$sysv_ok" = 1 ] && as -o "$p/sysv_asm.o" "$dir/sysv_asm.s"
        else
            an=llvm-mc
            llvm-mc -triple=x86_64-linux-gnu -filetype=obj -o "$p/rt_start.o" "$rtstart"
            llvm-mc -triple=x86_64-linux-gnu -filetype=obj -o "$p/rt_c.o" "$rtc"
            llvm-mc -triple=x86_64-linux-gnu -filetype=obj -o "$p/rt_export.o" tests/rt/rt_export.s
            [ "$sysv_ok" = 1 ] && llvm-mc -triple=x86_64-linux-gnu -filetype=obj -o "$p/sysv_asm.o" "$dir/sysv_asm.s"
        fi
        if [ "$L" = ld ]; then ln="GNU ld"; else ln=lld; fi
        export LOWEND_AS=$A LOWEND_LD=$L
        build "$p" tests/golden/traps.gir @traps traps "$an" "$ln" || continue
        build "$p" tests/golden/native.gir @spell spell "$an" "$ln" || continue
        build "$p" tests/golden/native.gir @main main "$an" "$ln" || continue
        build "$p" tests/golden/native.gir @mid mid "$an" "$ln" || continue
        build "$p" tests/golden/native.gir @calls_main calls_main "$an" "$ln" || continue
        for f in div via_slot down swap calls res8 fres6 tail8 tailn; do build "$p" tests/golden/native.gir "@$f" "$f" "$an" "$ln" || continue 2; done
        # the trap lines: against lowend run and against the file written by hand
        tab=$(printf '\t')
        while IFS="$tab" read -r args code text; do
            case "$args" in '#'*|'') continue ;; esac
            same "$A+$L" "$p/traps" tests/golden/traps.gir @traps $args
            n=$((n + 1))
            "$p/traps" $args >/dev/null 2>"$p/x.err"; rc=$?
            if [ "$rc" != "$code" ] || [ "$(cat "$p/x.err")" != "lowend: $text" ]; then
                say "FAIL $A+$L traps $args: exit $rc, want $code"; cat "$p/x.err"; fail=1
            fi
        done <tests/golden/traps.expect
        same "$A+$L" "$p/traps" tests/golden/traps.gir @traps 2 5
        # every spelling of a result at every width (all of them under the first pair)
        sv="0 -1 0x8000000000000000"
        [ "$A+$L" = as+ld ] && sv="0 1 -1 255 256 32768 65535 65536 -65536 -65537 0x7fffffffffffffff 0x8000000000000000 0xdeadbeefcafe"
        for a in $sv; do
            same "$A+$L" "$p/spell" tests/golden/native.gir @spell "$a"
        done
        same "$A+$L" "$p/main" tests/golden/native.gir @main 5 250
        same "$A+$L" "$p/main" tests/golden/native.gir @main -3 0
        for a in "3 1" "3 0" "7 1" "-9 1"; do same "$A+$L" "$p/mid" tests/golden/native.gir @mid $a; done
        same "$A+$L" "$p/calls_main" tests/golden/native.gir @calls_main 1
        # -O1 leaves out what neither the entry nor an export reaches, and keeps what they do
        for f in called dead; do
            if "$tool" build -O1 --no-pass inline tests/golden/unused.gir "@$f" -o "$p/unused_$f" "$p/rt_start.o" "$rtmin" >/dev/null 2>"$p/b.err"; then
                readelf -sW "$p/unused_$f" | awk '$4 == "FUNC" { print $8 }' | grep -xE 'cb|called|tailed|shown|dead|deader|lonely' | sort | tr '\n' ' ' >"$p/unused.syms"
                want="called cb shown tailed "; [ "$f" = dead ] && want="called cb dead deader shown tailed "
                [ "$(cat "$p/unused.syms")" = "$want" ] || { say "FAIL $A+$L: unused functions for @$f: kept $(cat "$p/unused.syms"), want $want"; fail=1; }
            else say "FAIL build -O1 unused.gir @$f ($A+$L):"; cat "$p/b.err"; fail=1; fi
        done
        same "$A+$L" "$p/unused_called" tests/golden/unused.gir @called 41
        for a in "100 7" "-100 7" "5 0" "-9223372036854775808 -1"; do same "$A+$L" "$p/div" tests/golden/native.gir @div $a; done
        for a in 0 9 -5; do same "$A+$L" "$p/via_slot" tests/golden/native.gir @via_slot "$a"; done
        for a in 0 3 10 -2; do same "$A+$L" "$p/down" tests/golden/native.gir @down "$a"; done
        for a in "1 2 0" "1 2 1" "1 2 7" "-5 9 1000"; do same "$A+$L" "$p/swap" tests/golden/native.gir @swap $a; done
        # results past the registers (in the caller's area, as the entry calls the function),
        # integers, floats and a tail call passing arguments on the stack
        for a in "5 7" "-1 0xff" "0x7fffffffffffffff 0x80"; do same "$A+$L" "$p/res8" tests/golden/native.gir @res8 $a; done
        for a in "0x1.8p+0 -0x1p+2" "-0x0p+0 nan" "inf 0x1.fffffep+127"; do same "$A+$L" "$p/fres6" tests/golden/native.gir @fres6 $a; done
        for a in "3 4" "-1 0x7fffffffffffffff"; do same "$A+$L" "$p/tail8" tests/golden/native.gir @tail8 $a; done
        # a million tail calls with stack arguments in a row: a call each would need far more
        # than the 8 MiB stack, a jump needs none
        same "$A+$L" "$p/tailn" tests/golden/native.gir @tailn 1000000 1 2 3 4 5 6 7
        # lowend calls C: libc's abs, by name (@PLT) and through its address (the GOT); lowend
        # run does not call externs, so the answers are written here
        for a in "-5 5" "7 7" "0 0" "-2147483647 0x7fffffff"; do
            n=$((n + 1))
            set -- $a
            got=$("$p/calls" "$1" 2>&1); rc=$?
            [ "$rc" = 0 ] && [ "$got" = "$2" ] || { say "FAIL $A+$L calls $1: exit $rc, printed '$got', want '$2'"; fail=1; }
        done
        # floats (tests/golden/native_float.gir; @fcmps gives its 14 predicates as bits 0 - 13): every operation on the values where the
        # rounding, NaN, -0 and the conversions' bounds show, inner calls with floats past the
        # registers, and libc's ldexp, ldexpf, copysign and frexp by name and through an address
        for f in farith fminmax farith32 fminmax32 fcmps fconv fconvu fconv8 fromint fbits calls_spread libc; do
            build "$p" tests/golden/native_float.gir "@$f" "f_$f" "$an" "$ln" || continue 2
        done
        # the grids of values in full under the first pair only: the others assemble and link
        # the same text, so a few values there show the code they built runs alike
        if [ "$A+$L" = as+ld ]; then
            fv="0x0p+0 -0x0p+0 0x1p+0 -0x1.8p+1 0x1.fffffffffffffp+1023 0x0.0000000000001p-1022 inf -inf nan nan:0x1 0x1.5555555555555p-2"
            fw="0x0p+0 -0x0p+0 -0x1.8p+1 inf nan 0x1.5555555555555p-2"
            fv32="0x0p+0 -0x0p+0 0x1p+0 -0x1.8p+1 0x1.fffffep+127 0x0.000002p-126 inf nan 0x1.555556p-2"
            fw32="-0x0p+0 0x1.8p+1 -inf nan"
        else
            fv="-0x0p+0 0x1.5555555555555p-2 nan"; fw="0x0p+0 -0x1.8p+1"
            fv32="0x0.000002p-126 0x1.555556p-2"; fw32="-0x0p+0 nan"
        fi
        for a in $fv; do
            for b in $fw; do
                same "$A+$L" "$p/f_farith" tests/golden/native_float.gir @farith "$a" "$b"
                same "$A+$L" "$p/f_fminmax" tests/golden/native_float.gir @fminmax "$a" "$b"
                same "$A+$L" "$p/f_fcmps" tests/golden/native_float.gir @fcmps "$a" "$b"
            done
        done
        for a in $fv32; do
            for b in $fw32; do
                same "$A+$L" "$p/f_farith32" tests/golden/native_float.gir @farith32 "$a" "$b"
                same "$A+$L" "$p/f_fminmax32" tests/golden/native_float.gir @fminmax32 "$a" "$b"
            done
        done
        for a in 0x0p+0 -0x1.fffffffffffffp-1 0x1.fffffffcp+30 0x1p+31 -0x1p+31 -0x1.00000002p+31 -0x1.000000004p+31 inf nan; do
            same "$A+$L" "$p/f_fconv" tests/golden/native_float.gir @fconv "$a"
        done
        for a in -0x1.fffffep-1 -0x1p+0 0x1.fffffep+63 0x1p+64 0x1p+63 0x1.8p+0 nan; do
            same "$A+$L" "$p/f_fconvu" tests/golden/native_float.gir @fconvu "$a"
        done
        for a in 0x1.fcp+6 0x1p+7 -0x1p+7 -0x1.01fffffffffffp+7 -0x1.02p+7; do
            same "$A+$L" "$p/f_fconv8" tests/golden/native_float.gir @fconv8 "$a"
        done
        for a in 0 1 -1 0x1000001 0x20000000000001 0x8000008000000000 0x8000008000000001 0x7fffffffffffffff 0x8000000000000000; do
            same "$A+$L" "$p/f_fromint" tests/golden/native_float.gir @fromint "$a"
        done
        for a in "0x1.8p+0 -0x0.000002p-126" "nan:0x5 nan" "-inf 0x0.000002p-126" "0x1.fffffffffffffp+1023 -0x0p+0"; do
            same "$A+$L" "$p/f_fbits" tests/golden/native_float.gir @fbits $a
        done
        for a in "0x1.8p+0 -0x1p-1 5" "-0x1p+3 0x1.8p+1 -129" "nan 0x1p+0 0x7fffffffffffffff"; do
            same "$A+$L" "$p/f_calls_spread" tests/golden/native_float.gir @calls_spread $a
        done
        # atomics (tests/golden/native_atomic.gir): every read-modify-write at each width, in a
        # slot, at an odd place and in data, a compare-and-swap that succeeds and one that fails
        # (of pointers too), stores of each order, fences
        for f in rmw64 rmw8 rmw16 cas32 casptr; do
            build "$p" tests/golden/native_atomic.gir "@$f" "a_$f" "$an" "$ln" || continue 2
        done
        for a in "5 0x30" "0 0" "-1 1" "0x8000000000000000 0x7fffffffffffffff"; do
            same "$A+$L" "$p/a_rmw64" tests/golden/native_atomic.gir @rmw64 $a
        done
        for a in "0x81 0x7f" "0 0xff" "0xff 1"; do same "$A+$L" "$p/a_rmw8" tests/golden/native_atomic.gir @rmw8 $a; done
        for a in "0x8001 3" "0xffff 0xffff" "0 0x8000"; do same "$A+$L" "$p/a_rmw16" tests/golden/native_atomic.gir @rmw16 $a; done
        for a in "7 7 9" "7 8 9" "0xffffffff 0xffffffff 0" "0 -1 5"; do same "$A+$L" "$p/a_cas32" tests/golden/native_atomic.gir @cas32 $a; done
        for a in 0 8 4; do same "$A+$L" "$p/a_casptr" tests/golden/native_atomic.gir @casptr "$a"; done
        # threads at once: lost updates of xadd, of the cmpxchg loops and of a G-IR cas loop, and
        # the store buffering that seq_cst stores and fences forbid; each test counts what went
        # wrong (tests/rt/rt_threads.c)
        if [ -n "$thr" ]; then
            build "$p" tests/golden/native_threads.gir @race race "$an" "$ln" "$thr" || continue
            for k in 0 1 2 3 4 5 6; do wants "$A+$L threads" "$p/race" 0 "$k"; done
        fi
        # 128-bit integers (tests/golden/native_wide.gir), carried in i64 halves: arithmetic,
        # shifts by counts below, at and past 64, counts of bits, comparisons, widening and
        # overflow, a loop (30!), select and switch, memory at an odd place; every function under
        # the first pair, those of carries, shifts and calls to C under the others
        if [ -n "$wid" ]; then
            if [ "$A+$L" = as+ld ]; then wfs="arith logic shifts rot bits cmps conv fact sel mem udiv sdiv mulhi mulo direct tof fromf fromfu fromchk"; else wfs="arith shifts udiv mulhi direct tof"; fi
            for f in $wfs; do
                build "$p" tests/golden/native_wide.gir "@$f" "w_$f" "$an" "$ln" "$wid" || continue 2
            done
            run() { case " $wfs " in *" $1 "*) shift; same "$@" ;; esac; }
            for a in "1 -1 -1 0" "0x1122334455667788 0x99aabbccddeeff00 -3 0x7fffffffffffffff" "0 0x8000000000000000 0 0x8000000000000000"; do
                run arith "$A+$L" "$p/w_arith" tests/golden/native_wide.gir @arith $a
                run logic "$A+$L" "$p/w_logic" tests/golden/native_wide.gir @logic $a
                run cmps "$A+$L" "$p/w_cmps" tests/golden/native_wide.gir @cmps $a
            done
            for a in "0 0 0 0" "1 2 2 1" "-1 0 0 -1" "5 0x8000000000000000 5 0x8000000000000000"; do
                run cmps "$A+$L" "$p/w_cmps" tests/golden/native_wide.gir @cmps $a
            done
            for a in "0 1" "0 0" "-1 -1" "0x8000 0" "0x0102030405060708 0x1112131415161718"; do
                run bits "$A+$L" "$p/w_bits" tests/golden/native_wide.gir @bits $a
            done
            for c in 0 1 63 64 65 127 128 200; do
                run shifts "$A+$L" "$p/w_shifts" tests/golden/native_wide.gir @shifts 0x8000000000000001 0x8000000000000002 "$c"
                run shifts "$A+$L" "$p/w_shifts" tests/golden/native_wide.gir @shifts 0x0123456789abcdef 0x7edcba9876543210 "$c"
                run rot "$A+$L" "$p/w_rot" tests/golden/native_wide.gir @rot 0x0123456789abcdef 0xfedcba9876543210 "$c"
            done
            for a in "-1 -5" "0x7fffffffffffffff 0x7fffffff" "0x8000000000000000 0x80000000" "5 7"; do
                run conv "$A+$L" "$p/w_conv" tests/golden/native_wide.gir @conv $a
            done
            for a in 0 1 30 34 40; do run fact "$A+$L" "$p/w_fact" tests/golden/native_wide.gir @fact "$a"; done
            for a in "1 -1" "0 5" "1 0x7fffffffffffffff" "1 -9223372036854775808" "1 0x8000000000000000"; do
                run sel "$A+$L" "$p/w_sel" tests/golden/native_wide.gir @sel $a
            done
            # division: by a divisor below 2^64 (two div instructions) and above (the loop), by
            # 2^127 and all ones, and the traps (0, and MIN / -1 when signed); the high half of
            # products and their overflow on the same pairs
            for a in "0x1122334455667788 0x99aabbccddeeff00 7 0" "-1 -1 3 1" "-1 -1 -1 -1" "-1 -1 0 0x8000000000000000" \
                "0x0123456789abcdef 0x7edcba9876543210 0x1000 0x10" "5 0 7 0" "-7 -1 2 0" "0 0x8000000000000000 -1 -1" \
                "0 0x8000000000000000 1 0" "1 2 0 0" "-1 0x7fffffffffffffff 0 0x8000000000000000"; do
                run udiv "$A+$L" "$p/w_udiv" tests/golden/native_wide.gir @udiv $a
                run sdiv "$A+$L" "$p/w_sdiv" tests/golden/native_wide.gir @sdiv $a
                run mulhi "$A+$L" "$p/w_mulhi" tests/golden/native_wide.gir @mulhi $a
                run mulo "$A+$L" "$p/w_mulo" tests/golden/native_wide.gir @mulo $a
            done
            # i128 arguments and results as the test runtime reads and spells them, and conversions
            # to and from floats at their edges (ties broken by the low half, 2^128 as an f32's
            # infinity, the bounds of fcvt and their neighbours, the traps)
            for a in "5 -3" "-65536 1" "65535 1" "0x8000000000000000 -9223372036854775808" \
                "340282366920938463463374607431768211455 1" "-170141183460469231731687303715884105728 -1" \
                "0x7fffffffffffffffffffffffffffffff 0x123456789abcdef00fedcba987654321"; do
                run direct "$A+$L" "$p/w_direct" tests/golden/native_wide.gir @direct $a
            done
            for a in 0 -1 0xffffffffffffffffffffffffffffffff -170141183460469231731687303715884105728 \
                0x80000000000004000000000000000000 0x80000000000004000000000000000001 0x80000080000000000000000000000000 \
                0x80000080000000000000000000000001 0x10000000000000800 0x10000000000000801 0xffffffffffffffff \
                0x8000000000000000 -18446744073709553665; do
                run tof "$A+$L" "$p/w_tof" tests/golden/native_wide.gir @tof "$a"
            done
            for a in "0x1.8p+100 -0x1.8p+100" "-0x1p+127 -0x1.fffffep+126" "-0x1.fffffffffffffp+62 -0x1p-1" \
                "0x1.fffffffffffffp+126 0x1.fffffep+126" "0x1p+63 -0x1p+63" "0x1.fffffffffffffp+63 0x1.8p+64" "-0x0p+0 0x0.000002p-126"; do
                run fromf "$A+$L" "$p/w_fromf" tests/golden/native_wide.gir @fromf $a
            done
            for a in 0x1.fffffffffffffp+127 0x1p+127 0x1.8p+64 -0x1.fffffffffffffp+63 0x1.8p+0; do
                run fromfu "$A+$L" "$p/w_fromfu" tests/golden/native_wide.gir @fromfu "$a"
            done
            for a in "0x1p+127 0x0p+0" "-0x1p+127 0x1.fffffep+127" "0x1.8p+0 -0x1p+0" "-0x1.0000000000001p+127 0x0p+0" \
                "nan 0x1p+0" "0x1p+0 inf" "-inf 0x1p+0" "0x1.fffffffffffffp+126 -0x1.fffffep-1"; do
                run fromchk "$A+$L" "$p/w_fromchk" tests/golden/native_wide.gir @fromchk $a
            done
            for a in "0x1122334455667788 -1" "-1 -1" "0 0"; do run mem "$A+$L" "$p/w_mem" tests/golden/native_wide.gir @mem $a; done
            # and C's __int128 both ways, by name and through an address (lowend run does not call externs)
            build "$p" tests/golden/native_wide.gir @cw w_cw "$an" "$ln" "$wid" || continue
            while IFS="$tab" read -r a want; do
                wants "$A+$L" "$p/w_cw" "$(printf '%s' "$want" | tr ' ' '\n')" $a
            done <<EOF
0x1122334455667788 0x99aabbccddeeff00 -3	0xddbb9977553310f3 0xccaa8866442201ff 0x89119a22ab33bc3d 0xcd55de66ef77f800
1 0 5	1 0 13 0
-1 -1 -1	1 0 -9 -1
0 0x8000000000000000 2	-2 0x7fffffffffffffff 2 0
EOF
        fi
        # lowend run does not call externs: ldexp(a, e), ldexpf(b, e), copysign(a, -1), frexp(a)
        # (fraction and exponent), the bits of ldexp called through its address
        wants "$A+$L" "$p/f_libc" "0x1.8p+3${nl}0x1p+2${nl}-0x1.8p+0${nl}0x1.8p-1${nl}1${nl}0x4028000000000000" 0x1.8p+0 3 0x1p-1
        wants "$A+$L" "$p/f_libc" "-0x0.0000000000004p-1022${nl}0x0p+0${nl}-0x1p+0${nl}-0x1p-1${nl}1${nl}0x8000000000000004" -0x1p+0 -1072 0x1p-1
        # lowend calls functions of C written in assembly (tests/rt/rt_c.s)
        for f in narrow dirty_name dirty_ptr aligned keep; do
            build "$p" tests/golden/native_c.gir "@$f" "c_$f" "$an" "$ln" "$p/rt_c.o" || continue 2
        done
        nl='
'
        # the 32 bits each narrow argument reached C with: i8 sext, i8 zext, i16 sext, i16 zext, i1 zext
        wants "$A+$L" "$p/c_narrow" "-128${nl}128${nl}-32768${nl}32768${nl}1" 0x80 0x8000 1
        wants "$A+$L" "$p/c_narrow" "127${nl}127${nl}32767${nl}32767${nl}0" 0x7f 0x7fff 0
        wants "$A+$L" "$p/c_narrow" "-1${nl}255${nl}-1${nl}65535${nl}1" 0xff 0xffff 1
        # i8 0x85, i16 0x8001, i32 0x80000001, i1 1 come back with every bit above them set
        for f in dirty_name dirty_ptr; do
            wants "$A+$L" "$p/c_$f" "133${nl}32769${nl}0x0000000080000001${nl}1"
        done
        # aligned on entry: called plainly, past a slot, from a function with stack arguments, past a slot aligned to 32
        wants "$A+$L" "$p/c_aligned" "1${nl}1${nl}1${nl}1" 3
        # values live across c_clobber, by name and through its address
        wants "$A+$L" "$p/c_keep" 98 5 7 9
        wants "$A+$L" "$p/c_keep" 4 0 0 0
        wants "$A+$L" "$p/c_keep" 12 -1 2 3
        # C calls lowend's exported functions directly: by prototype from C built by each compiler
        # (tests/rt/rt_export.c; the call's number, the answer C got, then lowend run of the same
        # function where its result is 64 bits wide), and from assembly with dirty upper bits
        # and markers in the callee-saved registers (a_drive in tests/rt/rt_export.s)
        for c in $ccs; do
            build "$p" tests/golden/native_export.gir @drive "x_$c" "$an" "$ln" "$dir/rt_export.$c.o" "$p/rt_export.o" "$p/rt_c.o" || continue 2
            while read -r k want f args; do
                wants "$A+$L $c" "$p/x_$c" "$want" "$k"
                [ "$f" = - ] || agrees "$A+$L $c $k" "$want" tests/golden/native_export.gir "$f" $args
            done <<EOF
0 0x00000001000100ff @x_mix 0xff 0xfffe 0xfffffffd 1 5 0xff
1 0x00000000800080f3 @x_mix 0x7f 0x7fff 0x7fffffff 0 -9 0x7f
2 0x0000000100010113 @x_many 1 2 3 4 5 6 0xff 0xffff 1 0xffffffff
3 0x0000000080008068 @x_many -1 -2 -3 -4 -5 -6 0x7f 0x7fff 0 0x7fffffff
4 -5 -
5 -128 -
6 8192 -
7 10 -
8 3 -
9 -7 -
10 11 -
EOF
        done
        # (the module refers to both callers: the first C compiler's object goes along)
        for c in $ccs; do
            build "$p" tests/golden/native_export.gir @drive_asm x_asm "$an" "$ln" "$dir/rt_export.$c.o" "$p/rt_export.o" "$p/rt_c.o" || continue 2
            wants "$A+$L asm" "$p/x_asm" 0x000000008000808c 0
            for k in 1 2 3 4; do wants "$A+$L asm" "$p/x_asm" 1 "$k"; done
            # exported functions are global, the rest local
            readelf -sW "$p/x_asm" | awk '$7 != "UND" && $8 != "" {print $8, $5, $4}' | sort -u >"$p/syms"
            for want in "x_mix GLOBAL FUNC" "x_many GLOBAL FUNC" "x_al4 GLOBAL FUNC" "drive LOCAL FUNC" "drive_asm LOCAL FUNC"; do
                n=$((n + 1))
                has "$want" "$p/syms" || { say "FAIL $A+$L: no symbol '$want'"; fail=1; }
            done
            break
        done
        # 400-shape SysV AMD64 C-interop suite (both compilers, all 4 assembler/linker pairs)
        if [ "$sysv_ok" = 1 ]; then
            first_c=
            for c in $ccs; do
                [ -z "$first_c" ] && first_c=$c
                build "$p" "$dir/sysv.gir" @sysv_drive "sysv_$c" "$an" "$ln" "$dir/sysv.$c.o" "$p/sysv_asm.o" || continue 2
                wants "$A+$L $c sysv" "$p/sysv_$c" 400
            done
            readelf -sW "$p/sysv_$first_c" | awk '$7 != "UND" && $8 != "" {print $8, $5, $4}' | sort -u >"$p/sysv_syms"
            for want in "lw_s_0 GLOBAL FUNC" "lw_sret24 GLOBAL FUNC" "cb_cmp LOCAL FUNC" "cb_reg LOCAL FUNC" "cb_mem LOCAL FUNC"; do
                n=$((n + 1))
                has "$want" "$p/sysv_syms" || { say "FAIL $A+$L: no symbol '$want' in sysv_$first_c"; fail=1; }
            done
            case "$A+$L" in
            as+ld|llvm-mc+ld.lld)
                build "$p" "$dir/sysv.gir" @sysv_self sysv_self "$an" "$ln" "$dir/sysv.$first_c.o" "$p/sysv_asm.o" || continue
                same "$A+$L sysv_self" "$p/sysv_self" "$dir/sysv.gir" @sysv_self
                ;;
            esac
        fi
        # the module's symbols stay local: only the entry and its description are global (the
        # module's own @main sits beside the runtime's main)
        readelf -sW "$p/main" | awk '$7 != "UND" && $8 != "" {print $8, $5, $4}' | sort -u >"$p/syms"
        for want in "__lw_entry GLOBAL FUNC" "__lw_entry_sig GLOBAL OBJECT" "main GLOBAL FUNC" "main LOCAL FUNC" \
            "spell LOCAL FUNC" "mid LOCAL FUNC" "calls_main LOCAL FUNC" "div LOCAL FUNC" "down LOCAL FUNC"; do
            n=$((n + 1))
            has "$want" "$p/syms" || { say "FAIL $A+$L: no symbol '$want'"; fail=1; }
        done
        n=$((n + 1))
        if grep -E '^(spell|mid|calls_main|div|via_slot|down) GLOBAL' "$p/syms"; then say "FAIL $A+$L: a module symbol is global"; fail=1; fi
        unset LOWEND_AS LOWEND_LD
    done
    printf '%d %d\n' "$n" "$fail" >"$p/result"
}

pair_pids=
for A in as llvm-mc; do
    for L in ld ld.lld; do
        ( run_pair "$A" "$L" >"$dir/$A+$L.log" 2>&1 ) &
        pair_pids="$pair_pids $!:$A+$L"
    done
done
for pp in $pair_pids; do
    pid=${pp%:*}; pair=${pp#*:}
    if ! wait "$pid"; then
        say "FAIL pair $pair exited abnormally"
        fail=1
    fi
done
for pair in as+ld as+ld.lld llvm-mc+ld llvm-mc+ld.lld; do
    [ -f "$dir/$pair.log" ] && cat "$dir/$pair.log"
    if [ -f "$dir/$pair/result" ]; then
        read -r pn pfail <"$dir/$pair/result"
        n=$((n + pn))
        [ "$pfail" = 0 ] || fail=1
    else
        say "FAIL pair $pair produced no result file"
        fail=1
    fi
done

# gdb walks the frames back from the trap routine through lowend's code (the frame notes) and reads
# the trap's source line. __lw_entry has no place; GNU as drops `.loc` with line 0, so its line is
# not compared. Four frames: main too, so that __lw_entry's notes are walked as well.
if command -v gdb >/dev/null 2>&1 && timeout 60 gdb -batch -nx -iex 'set debuginfod enabled off' -ex run --args /bin/true >/dev/null 2>&1; then
    for pair in as+ld llvm-mc+ld.lld; do
        n=$((n + 1))
        timeout 60 gdb -batch -nx -iex 'set debuginfod enabled off' -ex 'break __lw_trap' -ex run -ex bt --args "$dir/$pair/traps" 3 5 \
            2>/dev/null | sed -n 's/^\(#[0-9]*\) *\(0x[0-9a-f]* in \)\{0,1\}\([^ ]*\) (.*)\( at \(.*\)\)\{0,1\}$/\1 \3\4/p' |
            head -4 | sed 's/^\(#[0-9]* __lw_entry\) at .*/\1/' >"$dir/bt"
        if ! cmp -s "$dir/bt" tests/golden/traps.bt; then
            say "FAIL gdb's backtrace from __lw_trap ($pair):"; cat "$dir/bt"; fail=1
        fi
    done
else
    say "skipped gdb (it cannot run a program here)"
fi

# refusals
n=$((n + 1))
LOWEND_AS=/nonexistent/as "$tool" build tests/golden/traps.gir @traps -o "$dir/no" "$dir/as+ld/rt_start.o" "$rtmin" >/dev/null 2>"$dir/x.err"
rc=$?
if [ "$rc" != 4 ] || ! grep -q '^lowend: /nonexistent/as (LOWEND_AS) is not an executable file$' "$dir/x.err"; then
    say "FAIL a missing assembler: exit $rc"; cat "$dir/x.err"; fail=1
fi
n=$((n + 1))
"$tool" build tests/golden/unlowered.gir @div -o "$dir/no" "$rtmin" >/dev/null 2>"$dir/x.err"; rc=$?
if [ "$rc" != 1 ] || ! grep -q '^tests/golden/unlowered.gir: @over: not compiled: a byval parameter aligned to more than 16 bytes' "$dir/x.err"; then
    say "FAIL a module with a function not compiled: exit $rc"; cat "$dir/x.err"; fail=1
fi

for l in ld ld.lld; do # _start is lowend's own when no object has one, the main still the object's
    n=$((n + 1))
    LOWEND_LD=$l "$tool" build tests/golden/traps.gir @traps -o "$dir/half" "$rtmin" >/dev/null 2>"$dir/x.err" || { say "FAIL a build without a start object ($l)"; cat "$dir/x.err"; fail=1; }
    got=$("$dir/half" 2>&1); rc=$?
    [ "$rc" = 2 ] && [ "$got" = "rt_min: 2 argument(s), 0 given" ] || { say "FAIL the start of lowend with the main of an object ($l): exit $rc, $got"; fail=1; }
done

if [ "$fail" = 0 ]; then
    say "$n checks: executables from GNU as and llvm-mc, linked by GNU ld and lld, give lowend run's results, trap texts and exit values, and call C and are called by C as SysV says"
fi
exit "$fail"
