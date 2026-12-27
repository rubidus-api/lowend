#!/bin/sh
# a64_asm.sh - the aarch64 table's text is taken by both assemblers, which build the same bytes.
# Usage: sh tests/a64_asm.sh <a64_test> <work dir>
# Runs a64_test to write every form of every row, assembles the file with GNU as for aarch64 and
# with llvm-mc, and reads the objects back with a64_dis.py. A missing tool is counted as skipped,
# never as passed.
set -u
gen=${1:?usage: a64_asm.sh <a64_test> <work dir>}
dir=${2:?usage: a64_asm.sh <a64_test> <work dir>}
mkdir -p "$dir"
rm -f "$dir/forms_gnu.o" "$dir/forms_llvm.o"
"$gen" "$dir/forms.s" || exit 1
fail=0; objs=""
take() { # <name> <object> <command...>
    name=$1; o=$2; shift 2
    if ! command -v "$1" >/dev/null 2>&1; then printf 'a64_asm: skipped %s (not installed)\n' "$name"; return; fi
    if "$@" -o "$o" "$dir/forms.s" 2>"$dir/err"; then
        printf 'a64_asm: %s takes every form\n' "$name"; objs="$objs $o"
    else
        printf 'a64_asm: FAIL %s refuses:\n' "$name"; head -20 "$dir/err"; fail=1
    fi
}
take 'GNU as' "$dir/forms_gnu.o" aarch64-linux-gnu-as
take 'llvm-mc' "$dir/forms_llvm.o" llvm-mc -triple=aarch64-linux-gnu -filetype=obj
if [ "$fail" = 0 ] && [ -n "$objs" ]; then
    # shellcheck disable=SC2086
    python3 "$(dirname "$0")/a64_dis.py" "$dir/forms.s" $objs
    case $? in 0) ;; 2) printf 'a64_asm: skipped reading back\n' ;; *) fail=1 ;; esac
fi
exit $fail
