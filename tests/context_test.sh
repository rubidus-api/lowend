#!/bin/sh
# context_test.sh - newctx and swapctx in programs that run.
# Usage: sh tests/context_test.sh <lowend> <build dir> x86-64|aarch64|x86-64-windows
# tests/golden/context.gir gives what `lowend run` gives, at -O0 and -O1, with the C library and without, by each pair of
# assembler and linker; on x86-64 with musl where it is, and with --preserve-none. tests/golden/native_context.gir with
# tests/rt/rt_context.c: C on such a stack, printf of a double, a frame of several pages, a trap. A place that is not
# used right is asked of the interpreter (run_test). Skipped for a target whose tools are not there.
set -u
ulimit -c 0
tool=${1:?}; bin=${2:?}; t=${3:?usage: context_test.sh <lowend> <build dir> <target>}
case $t in
x86-64) cc=${CC:-cc} emu= as=as ld=ld ;;
aarch64) cc=aarch64-linux-gnu-gcc emu='qemu-aarch64 -L /usr/aarch64-linux-gnu' as=aarch64-linux-gnu-as ld=aarch64-linux-gnu-ld ;;
x86-64-windows) cc=x86_64-w64-mingw32-gcc emu='sh tests/wine.sh --' as=x86_64-w64-mingw32-as ld=x86_64-w64-mingw32-ld ;;
*) echo "context_test: no target $t"; exit 2 ;;
esac
[ $t = x86-64 ] && [ "$(uname -m)" != x86_64 ] && { echo "context_test: $t: skipped"; exit 0; }
for x in "$cc" $as $ld llvm-mc ld.lld $(case $t in aarch64) echo qemu-aarch64 ;; x86-64-windows) echo wine ;; esac); do
    command -v "$x" >/dev/null 2>&1 || { echo "context_test: $t: skipped (no $x)"; exit 0; }
done
[ $t = x86-64-windows ] && { sh tests/wine.sh || exit 1; }
dir=$bin/context-$t; mkdir -p "$dir"
n=0 fail=0
$cc -O2 $([ $t = x86-64-windows ] && echo -D_UCRT) -c tests/rt/rt_context.c -o "$dir/c.o" || exit 1
build() { # <what> <build's arguments>
    w=$1; shift
    "$tool" build --target $t "$@" -o "$dir/p.exe" $obj >"$dir/b" 2>&1 || { echo "context_test: FAIL $t: $w: not built"; cat "$dir/b"; fail=1; return 1; }
}
same() { # <what> <file with what is wanted> <arguments>: the output, and here the status
    w=$1 want=$2; shift 2; n=$((n + 1))
    timeout 60 $emu "$dir/p.exe" "$@" >"$dir/out" 2>&1; rc=$?
    [ $rc = 124 ] && { echo "context_test: FAIL $t: $w: $*: does not end"; exit 1; }
    echo "status $rc" >>"$dir/out"
    tr -d '\r' <"$dir/out" | cmp -s - "$want" || { echo "context_test: FAIL $t: $w: $*"; diff "$dir/out" "$want" | head -5; fail=1; }
}
g=tests/golden/context.gir
for f in "turns 9" "turns 1" "again 40" "self 2" main; do
    { "$tool" run $g @$f; echo "status $?"; } >"$dir/want.$(echo $f | tr ' ' _)" 2>&1
done
musl=$(ls /usr/lib/x86_64-linux-musl/libc.so 2>/dev/null)
obj=
for l in -O0 -O1; do
    for pair in "$as $ld" "llvm-mc ld.lld"; do
        for more in "" "--libc none" $([ $t = x86-64 ] && echo --preserve-none) ${musl:+$([ $t = x86-64 ] && echo "--libc=$musl")}; do
            case $more in --libc=*) more="--libc ${more#--libc=}" ;; esac
            for f in "turns 9" "turns 1" "again 40" "self 2" main; do
                [ "$l $pair" = "-O1 $as $ld" ] || [ "$f" = main ] || continue # each function once
                LOWEND_AS=${pair% *} LOWEND_LD=${pair#* } build "$f $l $pair $more" $l $more $g @${f% *} || continue
                case $f in *\ *) a=${f#* } ;; *) a= ;; esac
                same "$f $l $pair $more" "$dir/want.$(echo $f | tr ' ' _)" $a
            done
        done
    done
done
obj=$dir/c.o
for l in -O0 -O1; do
    build "with C $l" $l tests/golden/native_context.gir @drive || continue
    for a in 4 13; do same "with C $l" tests/golden/native_context.$a.expect $a; done
done
[ $fail = 0 ] && echo "context_test: $t: ok ($n programs' runs)"
exit $fail
