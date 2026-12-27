#!/bin/sh
# x64_asm.sh - the x86-64 table's text is taken by both assemblers.
# Usage: sh tests/x64_asm.sh <x64_test> <work dir>
# Runs x64_test to write every form of every row, assembles the file with GNU as and with
# llvm-mc, and reads each object back with x64_dis.py: both must take the text, and both
# must have built the instructions it names. A missing tool is counted as skipped, never as
# passed.
set -u
gen=${1:?usage: x64_asm.sh <x64_test> <work dir>}
dir=${2:?usage: x64_asm.sh <x64_test> <work dir>}
mkdir -p "$dir"
rm -f "$dir/forms_gnu.o" "$dir/forms_llvm.o"
"$gen" "$dir/forms.s" || exit 1
fail=0; ran=0
# GNU as and objdump read and write the host's machine code: they are used on an x86-64 host
# only. llvm-mc takes a target triple, so it runs anywhere.
native=0; [ "$(uname -m)" = x86_64 ] && native=1
if [ "$native" = 0 ]; then
    printf 'x64_asm: skipped GNU as (not an x86-64 host)\n'
elif command -v as >/dev/null 2>&1; then
    ran=$((ran + 1))
    if as -o "$dir/forms_gnu.o" "$dir/forms.s" 2>"$dir/gnu.err"; then
        printf 'x64_asm: GNU as takes every form\n'
    else
        printf 'x64_asm: FAIL GNU as refuses:\n'; head -20 "$dir/gnu.err"; fail=1
    fi
else
    printf 'x64_asm: skipped GNU as (not installed)\n'
fi
if command -v llvm-mc >/dev/null 2>&1; then
    ran=$((ran + 1))
    if llvm-mc -triple=x86_64-linux-gnu -filetype=obj -o "$dir/forms_llvm.o" "$dir/forms.s" 2>"$dir/llvm.err"; then
        printf 'x64_asm: llvm-mc takes every form\n'
    else
        printf 'x64_asm: FAIL llvm-mc refuses:\n'; head -20 "$dir/llvm.err"; fail=1
    fi
else
    printf 'x64_asm: skipped llvm-mc (not installed)\n'
fi
# Both assemblers took it: each object must read back, instruction by instruction, as the
# text that was written (x64_dis.py). The bytes may differ; the instructions may not.
objs=""
for o in "$dir/forms_gnu.o" "$dir/forms_llvm.o"; do [ -f "$o" ] && objs="$objs $o"; done
if [ "$fail" = 0 ] && [ "$ran" -gt 0 ] && [ "$native" = 0 ]; then
    printf 'x64_asm: skipped reading back (not an x86-64 host)\n'
elif [ "$fail" = 0 ] && [ "$ran" -gt 0 ]; then
    if command -v python3 >/dev/null 2>&1 && command -v objdump >/dev/null 2>&1; then
        # shellcheck disable=SC2086
        python3 "$(dirname "$0")/x64_dis.py" "$dir/forms.s" $objs || fail=1
    else
        printf 'x64_asm: skipped reading back (python3 or objdump not installed)\n'
    fi
fi
exit $fail
