#!/bin/sh
# cross_native.sh - executables for a target this machine is not: aarch64 Linux, run under
# qemu-aarch64, or x86-64 Windows, run under wine.
# Usage: sh tests/cross_native.sh <target> <lowend> <tests' build dir> mini
#        ... gen [native_test's options]
#        ... own|c|threads|unwind, and for Windows crt|args|host
# Builds the test runtime with the cross compiler (for Windows lowend's own runtime is used), then runs
# tests/mini/mini_test.sh or native_test for the target; or its own: every operation on every pair of
# edge values (a64_ops.py), with the constants and addresses that instructions take in too, and frames,
# calls and spills (tests/golden/native_a64.gir), at -O0 and -O1, the output, the messages and
# the status against lowend run's; or c: structs of every kind, narrow
# values and callbacks both ways between lowend and C built by gcc and by clang (aapcs_gen.py); or
# threads: atomics by several threads at once; or unwind: the notes of the frames read by the
# system's unwinder; or crt: C of the Universal CRT, and the older msvcrt.dll;
# or args: how a program without a C library splits its command line, against the Universal CRT;
# or host: lowend.exe itself, its text against lowend's and win_host_test.c. Without the cross tools it says it skipped.
set -u
ulimit -c 0 # a program that dies leaves no core here
target=${1:?usage: cross_native.sh <target> <lowend> <build dir> mini|gen|own|c|threads|unwind [options]}
tool=${2:?}; bin=${3:?}; what=${4:?}; shift 4
case $target in
aarch64) P=aarch64-linux-gnu triple=$P emu='qemu-aarch64 -L /usr/aarch64-linux-gnu' runs=qemu-aarch64 k=a64 ;;
x86-64-windows) P=x86_64-w64-mingw32 triple=x86_64-w64-windows-gnu emu='sh tests/wine.sh --' runs=wine k=win ;;
*) echo "cross_native: no target $target"; exit 2 ;;
esac
for t in $P-gcc $P-as $P-ld llvm-mc ld.lld $runs python3; do
    command -v "$t" >/dev/null 2>&1 || { echo "cross_native: skipped (no $t)"; exit 0; }
done
case "$what $*" in *--O1*) dir=$bin/$k-$what-O1 ;; *) dir=$bin/$k-$what ;; esac
mkdir -p "$dir"
rt= # the runtime objects every executable gets
if [ "$k" = a64 ]; then
    $P-gcc -std=gnu2x -O2 -fPIE -fno-stack-protector -c tests/rt/rt_min.c -o "$dir/rt_min.o" &&
        $P-as -o "$dir/rt_start.o" tests/rt/rt_start_a64.s || exit 1
    rt="$dir/rt_start.o $dir/rt_min.o"
else
    sh tests/wine.sh || exit 1 # makes its Windows, before several want it at once
fi

# builds and runs each line "FUNCTION ARGS" of a list; its count goes to $p/n
one() { # <level> <as> <ld> <file> <list>; -Oraw: -O1 with the values as the file gives them; -Oold: Windows' old C library
    case $1 in -Oraw) level="-O1 --no-pass aegraph --no-pass loads" ;; -Oold) level="-O1 --libc msvcrt.dll" ;; *) level=$1 ;; esac
    p=$dir/${5##*/}$1; bad=0; n=0; last=
    mkdir -p "$p"
    echo 0 >"$p/n"
    export LOWEND_AS=$2 LOWEND_LD=$3
    while read -r f args; do
        if [ "$f" != "$last" ]; then
            # shellcheck disable=SC2086 # the level is words
            "$tool" build --target $target $level "$4" "@$f" -o "$p/exe" $rt >/dev/null 2>"$p/err" ||
                { echo "cross_native: $target: FAIL build $1 $4 @$f:"; cat "$p/err"; return 1; }
            last=$f
        fi
        # shellcheck disable=SC2086 # the emulator and the arguments are words
        (ulimit -S -t 10; exec $emu "$p/exe" $args) >"$p/x.out" 2>"$p/x.err"; xr=$?
        # shellcheck disable=SC2086
        "$tool" run "$4" "@$f" $args >"$p/r.out" 2>"$p/r.err"; rr=$?
        n=$((n + 1))
        if [ "$xr" != "$rr" ] || ! cmp -s "$p/x.out" "$p/r.out" || ! cmp -s "$p/x.err" "$p/r.err"; then
            echo "cross_native: $target: FAIL $1 $2 $4 @$f $args: exit $xr, lowend run $rr; the first differences:"
            diff "$p/x.out" "$p/r.out" | head -5; diff "$p/x.err" "$p/r.err" | head -5; bad=1
            [ -z "${LOWEND_FIRST_FAILURE:-}" ] || return 1
        fi
    done <"$5"
    echo "$n" >"$p/n"
    return "$bad"
}

own() {
    g=tests/golden/native_a64.gir
    python3 tests/a64_ops.py "$dir/ops.gir" ints "$dir/ops_t.gir" >"$dir/ops.runs" && python3 tests/a64_ops.py "$dir/wide.gir" wide "$dir/wide_t.gir" >"$dir/wide.runs" &&
        python3 tests/a64_ops.py "$dir/isel.gir" isel "$dir/mem.gir" >"$dir/isel.runs" || return 1
    grep "^all" "$dir/isel.runs" >"$dir/isel.all"; grep -v "^all" "$dir/isel.runs" >"$dir/isel.mem"
    for m in ops wide; do grep "^all" "$dir/$m.runs" >"$dir/$m.all"; grep -v "^all" "$dir/$m.runs" >"$dir/$m.traps"; done
    cat >"$dir/own.runs" <<'END'
far 0
far -1
far 0x8182838485868788
aligned 5
aligned -9
calls_many 3 5
calls_many -7 0x123456789abcdef1
calls_at 3 5
calls_at -7 0x123456789abcdef0
turn 0 1 2 3 4 5 6 7 8 9 10
turn 1000003 1 2 3 4 5 6 7 8 9 10
spill 1 2
spill -5 0x7fffffffffffffff
choose 0
choose 1
choose 4095
choose 4097
choose -1
choose 0x123456789abcdef0
choose 255
deep 1000
seats 0x1.8p+1 -2 3 -0x1p-3 7 0x123456789abcdef00fedcba987654321
seats nan -1 0 inf 1 -1
keep 0x1.8p+1 -7 0x1p+100
keep -0x1p+0 0x7fffffffffffffffffffffffffffffff 0x1.8p+0
turnf 5 0x1p+0 9 0x1p+1
turnf 6 0x1p+0 9 0x1p+1
lanes 5 -9
lanes 0x123456789abcdef0 0x8182838485868788
lanes_turn 4 7
lanes_turn 5 7
lane_odd 5 -9
pickw 0
pickw -1
pickw 0x10000000000000000
pickw 0x80000000000000000000000000000000
pickw 5
deep 7
odd 0x8182838485868788
unwound 8
unwound 9
END
    pids=; fail=0
    for l in -O0 -O1; do
        for m in ops wide; do
            one $l $P-as $P-ld "$dir/$m.gir" "$dir/$m.all" & pids="$pids $!"
            one $l $P-as $P-ld "$dir/${m}_t.gir" "$dir/$m.traps" & pids="$pids $!"
        done
        one $l llvm-mc ld.lld $g "$dir/own.runs" & pids="$pids $!"
        one $l llvm-mc ld.lld "$dir/isel.gir" "$dir/isel.all" & pids="$pids $!"
        one $l llvm-mc ld.lld "$dir/mem.gir" "$dir/isel.mem" & pids="$pids $!"
    done
    for m in all mem; do
        f=isel; [ $m = all ] || f=mem
        one -Oraw llvm-mc ld.lld "$dir/$f.gir" "$dir/isel.$m" & pids="$pids $!"
    done
    for p in $pids; do wait "$p" || fail=1; done
    n=0
    for l in ops.all-O0 ops.all-O1 ops.traps-O0 ops.traps-O1 own.runs-O0 own.runs-O1 isel.all-O0 isel.all-O1 isel.all-Oraw isel.mem-Oraw isel.mem-O0 isel.mem-O1 wide.all-O0 wide.all-O1 wide.traps-O0 wide.traps-O1; do n=$((n + $(cat "$dir/$l/n"))); done
    [ "$n" = $((2 * $(cat "$dir/ops.runs" "$dir/own.runs" "$dir/isel.runs" "$dir/wide.runs" | wc -l) + $(wc -l <"$dir/isel.runs"))) ] || { echo "cross_native: $target: FAIL only $n runs"; fail=1; }
    for l in -O0 -O1; do # both assemblers read the text alike
        "$tool" asm --target $target $l $g -o "$dir/t.s" && $P-as "$dir/t.s" -o "$dir/t.gnu.o" &&
            llvm-mc -triple=$triple -filetype=obj "$dir/t.s" -o "$dir/t.llvm.o" || fail=1
        [ $k = a64 ] || continue # for COFF GNU as resolves the calls of a section, llvm-mc leaves them to the linker
        for o in gnu llvm; do $P-objcopy -O binary -j .text "$dir/t.$o.o" "$dir/t.$o.bin" || fail=1; done
        cmp "$dir/t.gnu.bin" "$dir/t.llvm.bin" || { echo "cross_native: $target: FAIL $l: the assemblers' bytes differ"; fail=1; }
    done
    for l in -O0 -O1; do # slots aligned to 32, 16 and 4096
        # shellcheck disable=SC2086
        "$tool" build --target $target $l $g @places -o "$dir/places" $rt >/dev/null || fail=1
        # shellcheck disable=SC2086
        got=$( (ulimit -S -t 10; exec $emu "$dir/places" 0) | tr '\n' ' ')
        case $got in 0x*[02468ace]0\ 0x*0\ 0x*000\ ) ;; *) echo "cross_native: $target: FAIL $l @places: $got"; fail=1 ;; esac
    done
    [ "$fail" = 0 ] && echo "cross_native: $target: ok ($n runs of its own modules, as lowend run gives them)"
    return "$fail"
}

# the unwinder reads the frame notes; the assembler is each in turn
unwind() {
    g=tests/golden/native_a64.gir; fail=0
    for l in -O0 -O1; do
        for as in $P-as llvm-mc; do
            "$tool" asm --target $target --no-pass inline $l $g -o "$dir/t.s" || fail=1
            if [ $as = llvm-mc ]; then llvm-mc -triple=$triple -filetype=obj "$dir/t.s" -o "$dir/t.o"; else $as "$dir/t.s" -o "$dir/t.o"; fi || fail=1
            $P-gcc -std=gnu2x -O2 -Wall -Wextra -funwind-tables tests/rt/rt_unwind$suffix.c tests/rt/rt_unwind$suffix.s "$dir/t.o" -o "$dir/unwind$l.exe" || fail=1
            # shellcheck disable=SC2086
            (ulimit -S -t 20; exec $emu "$dir/unwind$l.exe") >"$dir/unwind.out" || { echo "cross_native: $target: FAIL $l $as unwinding:"; cat "$dir/unwind.out"; fail=1; }
        done
        # a frame that leaves the page is dropped 4 KiB at a time, each part stored to
        awk -v down="$1" -v touch="$2" '$0 == "\t" down { want = 1; n++; next } want { if ($0 != "\t" touch) exit 1; want = 0 } END { exit want || !n }' "$dir/t.s" ||
            { echo "cross_native: $target: FAIL $l: a large frame without its probes"; fail=1; }
    done
    [ "$fail" = 0 ] && echo "cross_native: $target: ok (frames unwound from a trap: $(cat "$dir/unwind.out"))"
    return "$fail"
}

# lowend with C: each compiler's C, under both tool pairs and at both levels
with_c() {
    cs=$P-gcc
    if command -v clang >/dev/null 2>&1; then cs="$cs clang"; else echo "cross_native: $target: no clang, so C by gcc alone"; fi
    want=$(python3 tests/aapcs_gen.py "$dir/c.gir" "$dir/c.c" $target) || return 1
    pids=; fail=0; n=0
    for c in $cs; do
        flags=; [ "$c" = clang ] && flags="--target=$P -isystem /usr/$P/include"
        # shellcheck disable=SC2086 # the flags are words
        "$c" $flags -std=gnu17 -O2 $pie -fno-stack-protector -w -c "$dir/c.c" -o "$dir/c.$c.o" & pids="$pids $!"
    done
    for p in $pids; do wait "$p" || return 1; done
    pids=
    for c in $cs; do
        for l in -O0 -O1; do
            as=$P-as ld=$P-ld
            [ "$c$l" = "clang-O0" ] || [ "$c$l" = "$P-gcc-O1" ] && as=llvm-mc ld=ld.lld
            # shellcheck disable=SC2086 # lists of words
            (   LOWEND_AS=$as LOWEND_LD=$ld "$tool" build --target $target $clib $l "$dir/c.gir" @drive -o "$dir/$c$l" $rt "$dir/c.$c.o" $sys >/dev/null || exit 1
                got=$( (ulimit -S -t 60; exec $emu "$dir/$c$l") 2>&1)
                [ "$got" = "$want" ] || { echo "cross_native: $target: FAIL with C by $c at $l: '$got', want $want checks"; exit 1; } ) & pids="$pids $!"
            n=$((n + 1))
        done
    done
    for p in $pids; do wait "$p" || fail=1; done
    [ "$fail" = 0 ] && echo "cross_native: $target: ok ($n executables with C, $want checks in each)"
    return "$fail"
}

# lowend's atomics by threads at once (tests/rt/rt_threads.c): a lost update shows. This says nothing
# of the order on real hardware (tests/a64_order.py). Test 5 is left out: qemu 10 on an x86-64 host
# lets an ldar pass the stlr before it, which the architecture forbids; the same two instructions
# from gcc and from clang fail there as well.
threads() {
    # shellcheck disable=SC2086
    $P-gcc -std=c11 -O2 $pie -fno-stack-protector $nolse -c tests/rt/rt_threads.c -o "$dir/rt_threads.o" || return 1
    fail=0; n=0
    for l in -O0 -O1; do
        # shellcheck disable=SC2086
        "$tool" build --target $target $clib $l tests/golden/native_threads.gir @race -o "$dir/race$l" $rt "$dir/rt_threads.o" $threadlib >/dev/null || return 1
        for t in $tests; do
            # shellcheck disable=SC2086
            got=$( (ulimit -S -t 100; exec $emu "$dir/race$l" "$t") 2>&1)
            [ "$got" = 0 ] || { echo "cross_native: $target: FAIL $l threads, test $t: '$got' went wrong"; fail=1; }
            n=$((n + 1))
        done
    done
    [ "$fail" = 0 ] && echo "cross_native: $target: ok ($n runs of threads on one cell)"
    return "$fail"
}

# a program without a C library, C in it, gets the arguments ucrtbase.dll gets of the same line
args() {
    $P-gcc -std=gnu17 -O2 -Wall -Wextra tests/rt/rt_args_win.c -o "$dir/both.exe" && $P-gcc -std=gnu17 -O2 -Wall -Wextra -DCHILD -DUCRT tests/rt/rt_args_win.c -o "$dir/ucrt.exe" &&
        $P-gcc -std=gnu17 -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -DCHILD -c tests/rt/rt_args_win.c -o "$dir/child.o" || return 1
    printf 'gir 1 ptrbits=64\nfunc @unused($s) -> (st) {\n  return $s\n}\n' >"$dir/unused.gir"
    "$tool" build --target $target --libc none "$dir/unused.gir" @unused -o "$dir/none.exe" "$dir/child.o" >/dev/null || return 1
    # shellcheck disable=SC2086
    got=$( (ulimit -S -t 60; exec $emu "$dir/both.exe" "$dir/none.exe" "$dir/ucrt.exe") 2>&1) || { echo "cross_native: $target: FAIL arguments: $got"; return 1; }
    echo "cross_native: $target: ok (arguments without a C library as the Universal CRT makes them: $got)"
}

# the C libraries of Windows: the Universal CRT by lowend's own way to it and by mingw's import library, with C
# compiled for it, under both tool pairs; that lowend's way names each function in the DLL mingw's does; and the
# old msvcrt.dll, in answers, arguments and traps
crt() {
    fail=0; L=/usr/$P/lib
    $P-gcc -std=gnu17 -O2 -Wall -Wextra -Wno-format-truncation -D_UCRT -c tests/rt/rt_crt_win.c -o "$dir/crt.o" || return 1
    cat >"$dir/want" <<'END'
3 a b|18446744073709551615 -5000000000 1.500 1e+10 1234
10 [abcdefg] 11 -1 abcd 5 12-34 8 2.25/xy
4 12 8 word 99
2 48879 end
heap heap 3
bye
to stderr
exit 7
END
    made=0
    for t in "$P-as $P-ld" "llvm-mc ld.lld"; do
        for c in "" "--libc $L/libucrt.a"; do
            made=$((made + 1)); e=$dir/crt$made.exe
            # shellcheck disable=SC2086 # words
            LOWEND_AS=${t% *} LOWEND_LD=${t#* } "$tool" build --target $target $c tests/golden/native_crt.gir @unused -o "$e" "$dir/crt.o" >/dev/null || { fail=1; continue; }
            # shellcheck disable=SC2086
            { (ulimit -S -t 20; exec $emu "$e" "a b" c) 2>"$dir/crt.err"; r=$?; cat "$dir/crt.err"; echo "exit $r"; } >"$dir/got"
            cmp -s "$dir/want" "$dir/got" || { echo "cross_native: $target: FAIL C of the Universal CRT with $t $c:"; diff "$dir/want" "$dir/got"; fail=1; }
        done
    done
    count=
    for c in ucrt kernel32; do # lowend's names, against mingw's library of the same
        if [ $c = ucrt ]; then list='u_[a-z]*' own= other="--libc $L/libucrt.a" object=; else list=kernel32_names own="--libc none" other=$own object=$L/libkernel32.a; fi
        names=$(sed -n "/ $list\[\] = {/,/^};/p" src/o_import.c | grep -o '"[^"]*"' | tr -d '"')
        { echo "gir 1 ptrbits=64"; for f in $names; do echo "extern @$f(st) -> (st)"; done # how many have the address of the one before: 0
          echo "func @all() -> (i64) {"; echo "  %x0: i64 = const 0"; echo "  %p0: ptr = symaddr @main"; i=0
          for f in $names; do
              j=$((i + 1)); echo "  %p$j: ptr = symaddr @$f"; echo "  %c$j: i1 = icmp.eq %p$i, %p$j"; echo "  %i$j: i64 = zext %c$j"; echo "  %x$j: i64 = add %x$i, %i$j"; i=$j
          done; echo "  return %x$i"; echo "}"; echo "extern @main(st) -> (st)"; } >"$dir/$c.gir"
        for w in own mingw; do
            o=$own x=; [ $w = own ] || o=$other x=$object
            # shellcheck disable=SC2086
            LOWEND_AS=$P-as LOWEND_LD=$P-ld "$tool" build --target $target -O0 $o "$dir/$c.gir" @all -o "$dir/$c-$w.exe" $x >/dev/null || return 1
            $P-objdump -p "$dir/$c-$w.exe" | awk '/DLL Name:/ { d = $3 } /The Export|The Function/ { d = "" } d && NF >= 3 && $1 ~ /^[0-9a-f]+$/ && $NF !~ /^[0-9a-f]{8}$/ { print d, $NF }' | sort -u >"$dir/$c-$w"
        done
        if [ -n "$object" ]; then # lowend adds its own library to that program too, and wine starts one that asks for what is not there
            $P-nm "$object" 2>/dev/null | awk '$2 == "T" { print $3 }' | sort -u >"$dir/$c-has"
            lost=$(echo "$names" | sort | comm -23 - "$dir/$c-has")
            [ -z "$lost" ] || { echo "cross_native: $target: FAIL no function of $c:" $lost; fail=1; }
        fi
        k=$(echo "$names" | wc -l); count="$count $k names of $c,"
        [ "$(wc -l <"$dir/$c-own")" -ge "$k" ] && cmp "$dir/$c-own" "$dir/$c-mingw" || { echo "cross_native: $target: FAIL the DLLs of the $k names of $c:"; diff "$dir/$c-own" "$dir/$c-mingw" | head; fail=1; }
        [ "$( (ulimit -S -t 20; exec $emu "$dir/$c-own.exe") 2>&1)" = 0 ] || { echo "cross_native: $target: FAIL a program with every name of $c"; fail=1; }
    done
    g=tests/golden/native_a64.gir
    python3 tests/a64_ops.py "$dir/ops.gir" ints "$dir/ops_t.gir" | grep -v "^all" >"$dir/old.traps"
    printf '%s\n' "far -1" "calls_many -7 0x123456789abcdef1" "turn 0 1 2 3 4 5 6 7 8 9 10" "keep 0x1.8p+1 -7 0x1p+100" "deep 1000" >"$dir/old.runs"
    one -Oold $P-as $P-ld "$dir/ops_t.gir" "$dir/old.traps" & a=$!
    one -Oold llvm-mc ld.lld $g "$dir/old.runs" || fail=1
    wait $a || fail=1
    $P-objdump -p "$dir/old.runs-Oold/exe" | grep "DLL Name" | grep -qv msvcrt && { echo "cross_native: $target: FAIL --libc msvcrt.dll uses another"; fail=1; }
    [ "$fail" = 0 ] && echo "cross_native: $target: ok ($made executables with C of the Universal CRT,$count $(($(cat "$dir/old.traps-Oold/n") + $(cat "$dir/old.runs-Oold/n"))) runs with msvcrt.dll)"
    return "$fail"
}

# lowend built for Windows: it writes the text this lowend writes, and finds files and tools there
host() {
    fail=0; h=$(cd "$dir" && pwd)
    make -s -j4 CC=$P-gcc SAN= EXE=.exe BUILD_DIR="$h/build" "$h/build/lowend.exe" && $P-gcc -std=gnu2x -O2 -Wall -Wextra -municode tests/win_host_test.c -o "$h/win_host_test.exe" || return 1
    cat >"$h/same.sh" <<'END'
tool=$1; f=$2; h=$3
for t in x86-64 aarch64 x86-64-windows; do
    b=$h/$(basename "$f").$t
    sh tests/wine.sh -- "$h/build/lowend.exe" asm --target $t "$f" >"$b.w" 2>"$b.we"; w=$?
    "$tool" asm --target $t "$f" >"$b.l" 2>"$b.le"; l=$?
    [ $w = $l ] && cmp "$b.w" "$b.l" && cmp "$b.we" "$b.le" || { echo "cross_native: x86-64-windows: FAIL lowend.exe on $f for $t"; exit 1; }
done
END
    ls tests/golden/*.gir | xargs -P 8 -I{} sh "$h/same.sh" "$tool" {} "$h" || fail=1
    r=$PWD; rm -rf "$h/work"; mkdir "$h/work"
    (cd "$h/work" && sh "$r/tests/wine.sh" -- ../win_host_test.exe ../build/lowend.exe) || fail=1
    [ "$fail" = 0 ] && echo "cross_native: $target: ok (lowend.exe writes what lowend does for $(ls tests/golden/*.gir | wc -l) files and three targets)"
    return "$fail"
}

# what differs in the parts above
if [ $k = a64 ]; then
    pie=-fPIE nolse=-mno-outline-atomics clib='' sys='' threadlib='' tests='0 1 2 3 4 6' suffix=
else # the compilers' headers are msvcrt.dll's, so their C goes with mingw's way to it, and printf of the DLL
    L=/usr/$P/lib pie=-D__USE_MINGW_ANSI_STDIO=0 nolse='' tests='0 1 2 3 4 5 6' suffix=_win
    gcclib=$($P-gcc -print-libgcc-file-name)
    clib="--libc $L/libmsvcrt.a" sys="$gcclib $L/libkernel32.a" threadlib="$gcclib $L/libkernel32.a"
fi
case $what in
threads) threads ;;
mini) TARGET=$target exec sh tests/mini/mini_test.sh "$tool" "$bin/mini" "$dir/rt_min.o" tests/rt/rt_start_a64.s "$dir" ;;
gen) exec "$bin/native_test" "$tool" "$dir/rt_min.o" tests/rt/rt_start_a64.s "$dir" --target $target "$@" ;;
own) own ;;
unwind) if [ $k = a64 ]; then unwind 'sub sp, sp, #4096' 'str x29, [sp]'; else unwind 'subq $4096, %rsp' 'movq $0, (%rsp)'; fi ;;
c) with_c ;;
crt|args|host) [ $k = win ] || exit 2; $what ;;
*) echo "cross_native: '$what' is none of mini, gen, own, c, threads, unwind, crt, args and host"; exit 2 ;;
esac
