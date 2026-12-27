#!/bin/sh
# api_test.sh - liblowend.a as a client meets it.
#   1. its global names are exactly the functions lowend.h declares;
#   2. it asks the system for no process, file, environment or output;
#   3. tests/api_test.c builds against it as C99 and as C++, and passes both ways;
#   4. its texts and messages are the tool's, byte for byte;
#   5. the manual's example builds as written, and C calls what it compiled.
# Usage: sh tests/api_test.sh <cc> <build-dir> [sanitizer-flags]
set -eu
cc=$1; b=$2; san=${3:-}
lib=$b/liblowend.a; tool=$b/lowend; dir=$b/tests/api
mkdir -p "$dir"
fail=0
say() { printf 'api_test: %s\n' "$*"; }

sed -n 's/.*[ *]\(lowend_[a-z_]*\)(.*;$/\1/p' include/lowend.h | grep -v '^lowend_result$' | sort -u >"$dir/declared"
nm -g --defined-only "$lib" | awk 'NF == 3 { print $3 }' | sort -u >"$dir/global"
if [ -s "$dir/declared" ] && cmp -s "$dir/declared" "$dir/global"; then say "ok    global names are those of lowend.h"
else say "FAIL  global names differ from lowend.h"; diff "$dir/declared" "$dir/global" || true; fail=1; fi

if nm -u "$lib" | grep -E ' (fopen|open|getenv|posix_spawn.*|fork|exec.*|system|printf|puts|exit|setlocale|time)$'; then
    say "FAIL  the library reaches for the system"; fail=1
else say "ok    no process, file or environment"; fi

wrap=-Wl,--wrap=malloc,--wrap=realloc,--wrap=posix_memalign,--wrap=free
warn="-Wall -Wextra -Wpedantic -Werror"
case $cc in *clang*) cxx=clang++ ;; *) cxx=g++ ;; esac
# shellcheck disable=SC2086
"$cc" -std=c99 -D_POSIX_C_SOURCE=200809L $warn -O1 $san -Iinclude tests/api_test.c "$lib" $wrap -pthread -o "$dir/c"
sets=c
if command -v "$cxx" >/dev/null 2>&1; then
    # shellcheck disable=SC2086
    "$cxx" -x c++ -std=c++11 $warn -O1 $san -Iinclude tests/api_test.c -x none "$lib" $wrap -pthread -o "$dir/cxx"
    sets="c cxx"
else say "skipped C++ ($cxx not installed)"; fi
pids=
for s in $sets; do "$dir/$s" self docs/manual/add.gir tests/golden/walk.gir tests/golden/lanes.gir tests/golden/unlowered.gir & pids="$pids $!"; done
for p in $pids; do wait "$p" || fail=1; done

n=0
for f in tests/golden/*.gir docs/manual/*.gir tests/api_test.c; do
    for how in "check 1 check" "optimize 0 opt -O0" "optimize 1 opt -O1" "assemble 0 asm -O0" "assemble 1 asm -O1"; do
        # shellcheck disable=SC2086
        set -- $how; goal=$1 lv=$2; shift 2
        a=0; "$dir/c" "$goal" "$lv" "$f" >"$dir/a.out" 2>"$dir/a.err" || a=$?
        t=0; "$tool" "$@" "$f" >"$dir/t.out" 2>"$dir/t.err" || t=$?
        n=$((n + 1))
        if [ "$((a != 0))" != "$((t != 0))" ] || ! cmp -s "$dir/a.out" "$dir/t.out" || ! cmp -s "$dir/a.err" "$dir/t.err"; then
            say "FAIL  $how $f: differs from the tool ($a, $t)"; fail=1
        fi
    done
done
say "ok    $n texts and messages compared with the tool's"

# shellcheck disable=SC2086
"$cc" $san -Iinclude docs/manual/example.c "$lib" -o "$dir/example"
"$dir/example" docs/manual/add.gir >"$dir/add.s"
if [ "$(uname -m)" = x86_64 ]; then
    printf '#include <stdint.h>\nint64_t add(int64_t, int64_t);\nint main(void) { return add(40, 2) == 42 ? 0 : 1; }\n' >"$dir/use.c"
    if "$cc" "$dir/use.c" "$dir/add.s" -o "$dir/use" && "$dir/use"; then say "ok    C calls what the example compiled"
    else say "FAIL  the example's assembly"; fail=1; fi
fi

# 6. what make install puts in place is enough
make -s install BUILD_DIR="$b" CC="$cc" SAN="$san" PREFIX=/usr DESTDIR="$dir/root"
# shellcheck disable=SC2086
if "$cc" $san -I"$dir/root/usr/include" docs/manual/example.c -L"$dir/root/usr/lib" -llowend -o "$dir/installed" &&
    "$dir/installed" docs/manual/add.gir | cmp -s - "$dir/add.s" &&
    [ "$("$dir/root/usr/bin/lowend" --version)" = "lowend $(sed -n 's/.*VERSION_[A-Z]* \([0-9]*\)$/\1/p' include/lowend.h | paste -sd.)" ]; then say "ok    installed"
else say "FAIL  what is installed"; fail=1; fi
make -s uninstall PREFIX=/usr DESTDIR="$dir/root"
if [ -n "$(find "$dir/root" -type f)" ]; then say "FAIL  uninstall leaves files"; fail=1; fi
exit $fail
