#!/bin/sh
# check-deps.sh - the dependency rules the build keeps: clients see one header, the library sees no client.
#   1. a client that includes only lowend.h builds with -Iinclude alone;
#   2. a client that includes an internal header does not, and the compiler names that header;
#   3. a library file that includes a client header does not build with lowend's own flags;
#   4. no library source reaches outside its include paths with a relative "../" include;
#   5. the layers: m_* includes no t_* or l_*; o_* includes no m_*, t_* or l_*.
# Usage: sh tests/check-deps.sh <cc> <out-dir> <lowend-cflags...>
set -eu
cc=$1; out=$2; shift 2
mkdir -p "$out"
fail=0
say() { printf 'check-deps: %s\n' "$*"; }

if "$cc" -std=c23 -Iinclude -c tests/deps/client_ok.c -o "$out/client_ok.o" 2>"$out/client_ok.err"; then
    say "ok    client with lowend.h only builds"
else
    say "FAIL  client with lowend.h only does not build"; cat "$out/client_ok.err"; fail=1
fi

expect_reject() { # <label> <header> <source> <flags...>
    label=$1; header=$2; src=$3; shift 3
    if "$cc" -std=c23 "$@" -c "$src" -o "$out/reject.o" 2>"$out/reject.err"; then
        say "FAIL  $label: built, expected a rejection"; fail=1
    elif grep -q "$header" "$out/reject.err"; then
        say "ok    $label: rejected on $header"
    else
        say "FAIL  $label: rejected for another reason"; cat "$out/reject.err"; fail=1
    fi
}
expect_reject "client includes an internal header" g_base.h tests/deps/client_internal.c -Iinclude
expect_reject "library includes a client header" client_api.h tests/deps/lib_includes_client.c "$@"

# 5. layers: M-IR (m_*) knows no target (t_*) and no lowering (l_*); the output layer (o_*)
#    knows no instruction's meaning (m_*, t_*, l_*).
if grep -n '#[[:space:]]*include[[:space:]]*"[tl]_' src/m_*.c src/m_*.h 2>/dev/null; then
    say "FAIL  M-IR includes a target or lowering header"; fail=1
else
    say "ok    M-IR includes no target or lowering header"
fi
if grep -n '#[[:space:]]*include[[:space:]]*"[mtl]_' src/o_*.c src/o_*.h 2>/dev/null; then
    say "FAIL  the output layer includes an M-IR, target or lowering header"; fail=1
else
    say "ok    the output layer includes no M-IR, target or lowering header"
fi

if grep -n '#[[:space:]]*include[[:space:]]*"\.\./' src/*.c src/*.h include/*.h 2>/dev/null; then
    say "FAIL  relative ../ include in the library"; fail=1
else
    say "ok    no relative ../ include in the library"
fi
exit $fail
