#!/bin/sh
# check-globals.sh - the library keeps no mutable global state. No symbol of its
# objects lives in a writable section (.data, .bss, thread-local or common). Read-only data,
# including .data.rel.ro (read-only after relocation), is fine; symbols the sanitizers add
# (__asan*, __odr_asan*, __ubsan*, __sancov*) are not the library's state.
# Usage: sh tests/check-globals.sh <object>...
set -eu
found=$(objdump -t "$@" | awk '
    NF >= 5 && $0 !~ /^[^ ]+:/ {
        sec = $(NF-2); name = $NF
        if (sec ~ /^\.data\.rel\.ro/) next
        if (sec ~ /^(\.data|\.bss|\.tdata|\.tbss|\*COM\*)/ && name !~ /^_*(asan|odr_asan|ubsan|sancov)/ && name !~ /^\./)
            print sec, name
    }' || true)
if [ -n "$found" ]; then
    printf 'check-globals: FAIL writable data in the library:\n%s\n' "$found"
    exit 1
fi
printf 'check-globals: ok (%d object(s), no writable data)\n' "$#"
