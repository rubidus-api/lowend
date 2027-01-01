#!/bin/sh
# mutants.sh - the checks catch what they claim to catch. Each mutant breaks
# one rule in a fresh copy of the public tree; every mutant must build cleanly
# before its check runs, except mutants marked with expect_build_fail (caught
# by the compiler).
set -eu
cc=${1:-cc}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lowend-mutants.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM
fail=0

# MUTANTS=2/4 runs every fourth mutant from the second on, so that several runs can share the work.
# APPLY=1 builds and runs nothing: it says in a minute which mutants no longer fit the source.
part=${MUTANTS:-1/1}; turn=0; apply=${APPLY:-}
is_mine() { [ $(($1 % ${part#*/})) = $((${part%/*} % ${part#*/})) ]; }
mine() { turn=$((turn + 1)); is_mine $turn; }

# One unbroken copy is built first, and every mutant starts from it, so only what the mutant changed is
# compiled again. The test programs do not record which headers they read, so that holds for a change
# to src/*.c alone: settle() throws the build away for any other change.
mkdir "$tmp/base"
for p in Makefile README.md README.ko.md include src tests vendor; do cp -R "$p" "$tmp/base/"; done
mkdir "$tmp/base/docs" && cp -R docs/manual "$tmp/base/docs/"
[ -n "$apply" ] || (cd "$tmp/base" && make -s -j4 build-core build-native build-mini CC="$cc" >"$tmp/log" 2>&1) || {
    echo 'mutants: FAIL  the unbroken copy did not build'; tail -n 20 "$tmp/log"; exit 1; }

# A check that fails on the unbroken copy would "catch" every mutant: one of the runs that share the work
# sees that each passes there.
if [ -z "$apply" ] && is_mine 1; then
    cp -Rp "$tmp/base" "$tmp/whole"
    for step in test-core test-native test-mini; do
        (cd "$tmp/whole" && make -s -j6 "$step" CC="$cc" >"$tmp/log" 2>&1) || {
            printf 'mutants: FAIL  %s fails on the unbroken copy, so it shows nothing:\n' "$step"
            grep -nE 'FAIL|CHECK failed|rror|\*\*\*|SIGALRM|limit' "$tmp/log" | tail -n 20; tail -n 5 "$tmp/log"; exit 1; }
    done
    rm -rf "$tmp/whole"
    echo 'mutants: ok    every check passes on the unbroken copy'
fi

fresh() {
    if [ -n "$apply" ] && [ -d "$tmp/t" ]; then # only what the last one changed is put back
        diff -rq "$tmp/base" "$tmp/t" | while read -r w a b c _; do
            if [ "$w" = Only ]; then rm -rf "${b%:}/$c"; else cp -p "$a" "$c"; fi
        done
        return
    fi
    rm -rf "$tmp/t"
    if [ -n "$apply" ] || is_mine $((turn + 1)); then cp -Rp "$tmp/base" "$tmp/t"; return; fi
    mkdir "$tmp/t"; for p in Makefile README.md README.ko.md include src tests vendor docs; do cp -Rp "$tmp/base/$p" "$tmp/t/"; done
}
applied() { # <label>: the mutant changed something
    if diff -rq "$tmp/base" "$tmp/t" >/dev/null; then printf 'mutants: FAIL  did not change anything: %s\n' "$1"; fail=1; fi
}
settle() {
    for p in Makefile include src tests vendor; do diff -rq "$tmp/base/$p" "$tmp/t/$p" || :; done >"$tmp/changed"
    if grep -qvE '^Files [^ ]*/src/[a-z0-9_]+\.c and ' "$tmp/changed"; then rm -rf "$tmp/t/build"; fi
}
build_target() { # <test target> -> <build-only target>
    case "$1" in
    test-core | test-core-units | test-core-proofs | test-core-tools) printf 'build-core\n' ;;
    test-api | test-rt-*) printf 'build-core\n' ;;
    test-none-mem-* | test-none-args | test-*-context) printf 'build/lowend\n' ;;
    test-none-gen-*) printf 'build-native\n' ;;
    test-x64)    printf 'build-x64\n' ;;
    test-a64 | test-a64-text | test-a64-c | test-win-*) printf 'build-a64\n' ;;
    test-isel | test-lanes) printf 'build-x64\n' ;;
    test-native) printf 'build-native\n' ;;
    test-mini)   printf 'build-mini\n' ;;
    *) printf 'mutants: FAIL  no build target for %s\n' "$1" >&2; return 1 ;;
    esac
}
expect_fail() { # <label> <make target>
    mine || return 0
    bt=$(build_target "$2") || { fail=1; return; }
    [ -z "$apply" ] || { applied "$1"; return 0; }
    settle
    if ! (cd "$tmp/t" && make -s -j4 "$bt" CC="$cc" >"$tmp/log" 2>&1); then
        printf 'mutants: FAIL  %s did not build\n' "$1"
        tail -n 20 "$tmp/log"
        fail=1
        return
    fi
    steps=$2; [ "$2" = test-core ] && steps='test-core-own test-none test-x64 test-a64 test-isel test-lanes test-win' # the same tests, the quick ones first
    caught=0
    for step in $steps; do
        # a mutant may never end: no process gets more than 5 minutes of the CPU
        (ulimit -S -t 300; cd "$tmp/t" && LOWEND_FIRST_FAILURE=1 make -s -j3 "$step" CC="$cc" >"$tmp/log" 2>&1) && continue
        caught=1
        # a proof that ran out of time says nothing of the mutant: once more, and then the next step
        if grep -m1 -E 'FAIL' "$tmp/log" | grep -qE 'unknown: timeout|no answer in time'; then
            (ulimit -S -t 300; cd "$tmp/t" && LOWEND_FIRST_FAILURE=1 make -s -j3 "$step" CC="$cc" >"$tmp/log" 2>&1) && { caught=0; continue; }
            grep -m1 -E 'FAIL' "$tmp/log" | grep -qE 'unknown: timeout|no answer in time' && caught=2
        fi
        break
    done
    if [ $caught = 2 ]; then
        printf 'mutants: FAIL  %s: only a proof out of time, twice\n' "$1"; fail=1
    elif [ $caught = 0 ]; then
        printf 'mutants: FAIL  %s was not caught\n' "$1"; fail=1
    else
        # what caught it, so that a failure that has nothing to do with the mutant is seen
        printf 'mutants: ok    %s caught (%s; %s)\n' "$1" \
            "$(sed -n 's/^make.*\*\*\* \[[^ ]* \([^]]*\)\] .*/\1/p' "$tmp/log" | head -n 1)" \
            "$(grep -m1 -E 'FAIL|CHECK failed|rror:|timed out|refuses|[1-9][0-9]* (differ|failures)' "$tmp/log" | cut -c1-160)"
    fi
}
exact_mutant() { # <label> <file> <old, exact> <new> <target>
    fresh
    python3 - "$tmp/t/$2" "$3" "$4" <<'P' || { printf 'mutants: FAIL  did not apply: %s\n' "$1"; fail=1; }
import sys
f, old, new = sys.argv[1:]
s = open(f, encoding="utf-8").read()
if s.count(old) != 1:
    sys.exit(1)
open(f, "w", encoding="utf-8").write(s.replace(old, new))
P
    expect_fail "$1" "$5"
}
expect_build_fail() { # <label> <make build target>
    mine || return 0
    [ -z "$apply" ] || { applied "$1"; return 0; }
    settle
    if (cd "$tmp/t" && make -s "$2" CC="$cc" >"$tmp/log" 2>&1); then
        printf 'mutants: FAIL  %s built (expected a build failure)\n' "$1"; fail=1
    elif grep -qE '\.(c|h|inc):[0-9]+:[0-9]+: (fatal )?error:' "$tmp/log"; then
        printf 'mutants: ok    %s caught by build\n' "$1"
    else
        printf 'mutants: FAIL  %s failed for a reason other than a compiler error\n' "$1"
        tail -n 20 "$tmp/log"
        fail=1
    fi
}

fresh; printf 'int g_counter;\nint g_bump(void) { return ++g_counter; }\n' >>"$tmp/t/src/g_base.c"
expect_fail "a mutable global in the library" test-core

fresh; printf '\n' >>"$tmp/t/vendor/proven/src/proven/arena.c"
expect_fail "an edited vendored file" test-core

fresh; printf 'x\n' >"$tmp/t/vendor/proven/src/proven/extra.c"
expect_fail "a file added to the vendored copy" test-core

fresh; sed -i 's|#include "g_base.h"|#include "g_base.h"\n#include "../tests/deps/client/client_api.h"|' "$tmp/t/src/g_base.c"
expect_fail "a relative include reaching a client header" test-core

fresh; sed -i 's|if (cap > G_INDEX_MAX) return G_ERR_OVERFLOW;||' "$tmp/t/src/g_base.c"
expect_fail "a vector that no longer refuses a 32-bit overflow" test-core

fresh; sed -i 's|G_SIG_TRAPIF,    G_SUBK_NONE,    G_OPF_STATE \| G_OPF_TRAPS,|G_SIG_TRAPIF,    G_SUBK_NONE,    G_OPF_TRAPS,|' "$tmp/t/src/g_ops.inc"
grep -q 'G_SIG_TRAPIF,    G_SUBK_NONE,    G_OPF_TRAPS,' "$tmp/t/src/g_ops.inc" || { echo 'mutants: FAIL  trapif mutant did not apply'; fail=1; }
expect_fail "an operation that may trap without taking the state token" test-core

fresh; sed -i 's|    case G_SIG_FENCE:    a = 0;  r = 0;  break;||' "$tmp/t/src/g_ops.c"
expect_build_fail "a value shape no switch handles" build/liblowend.a # caught by the compiler (-Wswitch)

fresh; sed -i 's|    if (s.nargs >= 0 ? nargs != (uint32_t)s.nargs + st : nargs < st) return G_ERR_INVALID_ARG;||' "$tmp/t/src/g_build.c"
expect_fail "a builder that no longer checks operand counts" test-core

fresh; sed -i 's|    if (!region_open(m, b->at)) return G_ERR_INVALID_ARG;||' "$tmp/t/src/g_build.c"
expect_fail "a builder that appends after a terminator" test-core

fresh; sed -i 's|g_put(p->s, "yield");|g_put(p->s, "exit 0");|' "$tmp/t/src/g_print.c"
expect_fail "a printer whose text drifts from the golden file" test-core

fresh; sed -i 's|    if (e == nullptr \|\| e->s == nullptr) {|    if (e == nullptr) {|' "$tmp/t/src/g_parse.c"
! grep -q 'if (e == nullptr || e->s == nullptr) {' "$tmp/t/src/g_parse.c" || { echo 'mutants: FAIL  reader mutant did not apply'; fail=1; }
expect_fail "a reader that takes undefined names" test-core

fresh; sed -i 's|    if (u.hi == 0 \&\& u.lo < 65536) {|    if (u.hi == 0 \&\& u.lo < 65535) {|' "$tmp/t/src/g_text.c"
grep -q 'u.lo < 65535' "$tmp/t/src/g_text.c" || { echo 'mutants: FAIL  number mutant did not apply'; fail=1; }
expect_fail "a printer that moves the decimal threshold of integers" test-core

fresh; sed -i 's|"v,v",     "align:u32!,class:u8,volatile", "-")|"v,v",     "volatile,align:u32!,class:u8", "-")|' "$tmp/t/src/g_ops.inc"
grep -q '"volatile,align:u32!,class:u8"' "$tmp/t/src/g_ops.inc" || { echo 'mutants: FAIL  form mutant did not apply'; fail=1; }
expect_fail "an op table whose attribute order drifts from the golden text" test-core

fresh; sed -i 's|    case G_SHR_S: \*out = (u128)(sa >> s) \& m; return I_OK;|    case G_SHR_S: *out = a >> s; return I_OK;|' "$tmp/t/src/g_run.c"
grep -q 'case G_SHR_S: \*out = a >> s;' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  interpreter shift mutant did not apply'; fail=1; }
expect_fail "an interpreter whose shr.s shifts in zeros" test-core

fresh; sed -i 's|            x->nctl -= ni->aux;|            x->nctl -= ni->aux ? ni->aux - 1 : 0;|' "$tmp/t/src/g_run.c"
grep -q 'ni->aux ? ni->aux - 1 : 0;' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  interpreter exit mutant did not apply'; fail=1; }
expect_fail "an interpreter whose exit k leaves one region too few" test-core

fresh; sed -i 's|    if (a < o->addr \|\| a - o->addr > o->size \|\| n > o->size - (a - o->addr)) return G_RUN_WHY_BOUNDS;|    if (a < o->addr \|\| a - o->addr > o->size \|\| n > o->size - (a - o->addr) + 1) return G_RUN_WHY_BOUNDS;|' "$tmp/t/src/g_run.c"
grep -q 'n > o->size - (a - o->addr) + 1) return' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  interpreter bounds mutant did not apply'; fail=1; }
expect_fail "an interpreter whose bounds let one byte past the end" test-core

fresh; sed -i 's|    pop_to(x->r, fr->obj);|    (void)fr->obj;|' "$tmp/t/src/g_run.c"
grep -q '    (void)fr->obj;' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  interpreter liveness mutant did not apply'; fail=1; }
expect_fail "an interpreter whose slots outlive their call" test-core

fresh; sed -i 's|^            remove_obj(r, (uint32_t)k);$|            if (false) remove_obj(r, (uint32_t)k);|' "$tmp/t/src/g_run.c"
grep -q '            if (false) remove_obj(r, (uint32_t)k);' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  interpreter slot-rerun mutant did not apply'; fail=1; }
expect_fail "an interpreter that keeps a slot whose node runs again" test-core

fresh; sed -i 's|        x->r->shadow\[at + k\] = 1;|        (void)0;|' "$tmp/t/src/g_run.c"
grep -q '        (void)0;' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  interpreter zero-fill mutant did not apply'; fail=1; }
expect_fail "an interpreter whose stores leave their bytes counted as unwritten" test-core

fresh; sed -i 's|(rest == half \&\& (sticky \|\| (k \& 1)))|(rest == half \&\& sticky)|' "$tmp/t/src/g_run.c"
grep -q '(rest == half && sticky)' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  interpreter rounding mutant did not apply'; fail=1; }
expect_fail "an interpreter that rounds float ties down, not to even" test-core

fresh; sed -i 's|        y = bin_const(g, G_AND, bin_const(g, G_OR, y, t, 1, 0), t, mlo, mhi);|        y = bin_const(g, G_AND, y, t, mlo, mhi);|' "$tmp/t/tests/g_gen.c"
grep -q 'y = bin_const(g, G_AND, y, t, mlo, mhi);' "$tmp/t/tests/g_gen.c" || { echo 'mutants: FAIL  generator guard mutant did not apply'; fail=1; }
expect_fail "a generator whose .nt division may divide by zero" test-core

fresh; sed -i 's|        rc = out.trap != G_NONE ? g_mod_trapinfo(&m, (g_trap){out.trap})->exit_value : G_RUN_EXIT_NOCODE;|        rc = 0;|' "$tmp/t/src/lowend_main.c"
grep -qF 'exit_value : G_RUN_EXIT_NOCODE;' "$tmp/t/src/lowend_main.c" && { echo 'mutants: FAIL  tool exit mutant did not apply'; fail=1; }
expect_fail "a tool whose run exits 0 after a trap" test-core

fresh; sed -i '/case TX_CMP:/,/break;/ s|two(&w, in, 1, 0, wd, wd);|two(\&w, in, 0, 1, wd, wd);|' "$tmp/t/src/t_x64.c"
grep -q 'two(&w, in, 0, 1, wd, wd);' "$tmp/t/src/t_x64.c" || { echo 'mutants: FAIL  x86 cmp mutant did not apply'; fail=1; }
expect_fail "an x86-64 cmp written with its operands swapped (both assemblers take it)" test-x64

fresh; sed -i 's|T_OP(MOVZB,    "movzb"|T_OP(MOVZB,    "movsb"|' "$tmp/t/src/t_x64_ops.inc"
grep -q 'T_OP(MOVZB,    "movsb"' "$tmp/t/src/t_x64_ops.inc" || { echo 'mutants: FAIL  x86 movzb mutant did not apply'; fail=1; }
expect_fail "an x86-64 zero-extending move spelled as a sign-extending one" test-x64

fresh; sed -i 's|    } else if (x->w >= 4 \&\& !x->keep) { /\* a 32-bit write clears the upper half \*/|    } else if (x->w >= 8) {|' "$tmp/t/tests/m_sim.c"
grep -q '    } else if (x->w >= 8) {' "$tmp/t/tests/m_sim.c" || { echo 'mutants: FAIL  simulator 32-bit write mutant did not apply'; fail=1; }
expect_fail "a simulator whose 32-bit writes keep the upper half (the CPU disagrees)" test-x64

fresh; sed -i 's|        nv.d = (old.d \& ~m) \| (x->undef ? 0 : m);|        nv.d = x->undef ? 0 : ~0ull;|' "$tmp/t/tests/m_sim.c"
! grep -q 'nv.d = (old.d & ~m)' "$tmp/t/tests/m_sim.c" || { echo 'mutants: FAIL  simulator defined-bits mutant did not apply'; fail=1; }
expect_fail "a simulator that counts the upper bits of a narrow def as defined" test-x64

fresh; sed -i 's|                    s->v\[pr\] = tmp\[k\];|                    s->v[pr] = s->v[*(const uint32_t *)g_vec_at(\&f->pool, bo->args + k)]; (void)tmp;|' "$tmp/t/tests/m_sim.c"
grep -q 's->v\[pr\] = s->v\[\*(const uint32_t \*)g_vec_at(&f->pool, bo->args + k)\];' "$tmp/t/tests/m_sim.c" || { echo 'mutants: FAIL  simulator copy mutant did not apply'; fail=1; }
expect_fail "a simulator that passes block parameters one at a time" test-x64

fresh; perl -0pi -e 's/if \(fnan\(a, w\)\) return a \| fquiet\(w\);\n    if \(fnan\(b, w\)\) return b \| fquiet\(w\);/if (fnan(b, w)) return b | fquiet(w);\n    if (fnan(a, w)) return a | fquiet(w); \/\*m\*\//' "$tmp/t/tests/m_sim.c"
grep -q 'return a | fquiet(w); /\*m\*/' "$tmp/t/tests/m_sim.c" || { echo 'mutants: FAIL  simulator NaN order mutant did not apply'; fail=1; }
expect_fail "a simulator that passes on the second operand's NaN before the first's" test-x64

fresh; sed -i 's|    if (fnan(a, w) \|\| fnan(b, w) \|\| (fzero(a, w) \&\& fzero(b, w))) return b;|    if (fnan(a, w) \|\| fnan(b, w) \|\| (fzero(a, w) \&\& fzero(b, w))) return a;|' "$tmp/t/tests/m_sim.c"
grep -q '(fzero(a, w) && fzero(b, w))) return a;' "$tmp/t/tests/m_sim.c" || { echo 'mutants: FAIL  simulator min mutant did not apply'; fail=1; }
expect_fail "a simulator whose minsd and maxsd give the first operand on NaN or zeros" test-x64

fresh; sed -i 's|        g_put(o, wd == 4 \|\| wd == 16 ? "s " : "d ");|        g_put(o, wd == 4 \|\| wd == 16 ? "d " : "s ");|' "$tmp/t/src/t_x64.c"
grep -qF 'g_put(o, wd == 4 || wd == 16 ? "d " : "s ");' "$tmp/t/src/t_x64.c" || { echo 'mutants: FAIL  SSE suffix mutant did not apply'; fail=1; }
expect_fail "scalar SSE rows spelled at the other float width" test-x64

fresh; sed -i '/    case G_TY_I8:/{n;s|        q = newreg(x, 1, M_RC_INT);|        return r;|}' "$tmp/t/src/l_x64.c"
grep -q '        return r;' "$tmp/t/src/l_x64.c" && ! grep -A1 '    case G_TY_I8:' "$tmp/t/src/l_x64.c" | grep -q 'q = newreg' || { echo 'mutants: FAIL  lowering widen mutant did not apply'; fail=1; }
expect_fail "a lowering that leaves an i8 result unwidened after a 32-bit add" test-x64

fresh; sed -i 's|        w = (unsigned)bytes_of(t); /\* the narrow cmp|        w = opw(t); /* the narrow cmp|' "$tmp/t/src/l_x64.c"
grep -q '        w = opw(t); /\* the narrow cmp' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  lowering narrow compare mutant did not apply'; fail=1; }
expect_fail "a lowering that compares signed i8 and i16 at 32 bits" test-x64

fresh; sed -i 's|        uint32_t c = nb < 4 ? two_imm(x, T_X64_AND, 4, b, (int64_t)bits_of(t) - 1) : b;|        uint32_t c = b;|' "$tmp/t/src/l_x64.c"
grep -q '^        uint32_t c = b;$' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  lowering shift count mutant did not apply'; fail=1; }
expect_fail "a lowering that does not cut an i8 or i16 shift count to the width" test-x64

fresh; sed -i 's|            if (sg \&\& minus1) { /\* (a ^ MIN) \| (b ^ -1) is 0 just then|            if (false) { /* removed|' "$tmp/t/src/l_x64.c"
grep -q 'if (false) { /\* removed' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  lowering division check mutant did not apply'; fail=1; }
expect_fail "a lowering that does not check signed MIN / -1 before dividing (the CPU faults instead of the trap routine)" test-x64

fresh; sed -i 's|            for (uint64_t off = 0; off < size;) {|            for (uint64_t off = size; off < size;) {|' "$tmp/t/src/l_x64.c"
grep -q 'for (uint64_t off = size; off < size;)' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  lowering slot fill mutant did not apply'; fail=1; }
expect_fail "a lowering that leaves a small slot's zero fill out" test-x64

fresh; sed -i 's|            E(x, MOV, (unsigned)nb, 0, mo, U(v));|            E(x, MOV, 8, 0, mo, U(v));|' "$tmp/t/src/l_x64.c"
grep -q '            E(x, MOV, 8, 0, mo, U(v));' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  lowering store width mutant did not apply'; fail=1; }
expect_fail "a lowering whose narrow stores write 8 bytes (seen only in the bytes left behind)" test-x64

fresh; sed -i 's|            else fn(x, b, o->reg, m_pos(s, early ? 0 : 2), false, ctx);|            else fn(x, b, o->reg, m_pos(s, 0), false, ctx);|' "$tmp/t/src/m_live.c"
grep -q '            else fn(x, b, o->reg, m_pos(s, 0), false, ctx);' "$tmp/t/src/m_live.c" || { echo 'mutants: FAIL  liveness late use mutant did not apply'; fail=1; }
expect_fail "a liveness that reads a late use as an early one" test-x64

fresh; sed -i 's|walk(x, b, v, l->block_from\[b\] + 3, true, nullptr);|walk(x, b, v, l->block_from[b], true, nullptr);|' "$tmp/t/src/m_live.c"
grep -q 'walk(x, b, v, l->block_from\[b\], true, nullptr);' "$tmp/t/src/m_live.c" || { echo 'mutants: FAIL  liveness parameter mutant did not apply'; fail=1; }
expect_fail "a liveness that starts a block parameter at the block's first position" test-x64

fresh; sed -i 's|&& m_live_at(l, v, m_pos(s, 3))) l->crosses_call\[v\] = true;|) l->crosses_call[v] = true;|' "$tmp/t/src/m_live.c"
grep -q ') l->crosses_call\[v\] = true;' "$tmp/t/src/m_live.c" && ! grep -q 'm_pos(s, 3))) l->crosses_call' "$tmp/t/src/m_live.c" || { echo 'mutants: FAIL  liveness call mutant did not apply'; fail=1; }
expect_fail "a liveness that counts a value read late by a call as living across it" test-x64

fresh; sed -i 's|if (nr > l->rfirst\[v\] \&\& em->start <= l->ranges\[nr - 1\].end) {|if (nr > l->rfirst[v] \&\& em->start < l->ranges[nr - 1].end) {|' "$tmp/t/src/m_live.c"
grep -q 'em->start < l->ranges\[nr - 1\].end) {' "$tmp/t/src/m_live.c" || { echo 'mutants: FAIL  liveness range join mutant did not apply'; fail=1; }
expect_fail "a liveness that leaves two touching ranges of one vreg apart" test-x64

fresh; sed -i 's|        for (uint32_t i = 1; i < l->ucount\[v\]; i++)|        for (uint32_t i = 1; i < 1; i++)|' "$tmp/t/src/m_live.c"
grep -q 'for (uint32_t i = 1; i < 1; i++)' "$tmp/t/src/m_live.c" || { echo 'mutants: FAIL  liveness use order mutant did not apply'; fail=1; }
expect_fail "a liveness whose use positions keep operand order (a late use before an early one)" test-x64

fresh; sed -i 's|            uint64_t cl = d ? d->clobbers : 0;|            uint64_t cl = 0;|' "$tmp/t/src/m_check.c"
grep -q '            uint64_t cl = 0;' "$tmp/t/src/m_check.c" || { echo 'mutants: FAIL  checker clobber mutant did not apply'; fail=1; }
expect_fail "an allocation checker that forgets what a call breaks" test-x64

fresh; sed -i 's|                if (uses) read(c, M_CR_FLAGS,|                if (false) read(c, M_CR_FLAGS,|' "$tmp/t/src/m_check.c"
grep -q 'if (false) read(c, M_CR_FLAGS,' "$tmp/t/src/m_check.c" || { echo 'mutants: FAIL  checker flags mutant did not apply'; fail=1; }
expect_fail "an allocation checker that lets anything stand between cmp and jcc" test-x64

fresh; sed -i 's|                    read(c, M_CR_PARAM, b, i2, m_func_pool(c->f, o->args + j), c->ploc\[t->params + j\], "the value passed");|                    (void)t;|' "$tmp/t/src/m_check.c"
grep -q '                    (void)t;' "$tmp/t/src/m_check.c" || { echo 'mutants: FAIL  checker parameter mutant did not apply'; fail=1; }
expect_fail "an allocation checker that does not look where a jump leaves its values" test-x64

fresh; sed -i 's|            if (!read) pick = k;|            if (!read \|\| true) pick = k;|' "$tmp/t/src/m_moves.c"
grep -q 'if (!read || true) pick = k;' "$tmp/t/src/m_moves.c" || { echo 'mutants: FAIL  parallel move mutant did not apply'; fail=1; }
expect_fail "parallel moves done one after another, cycles and all" test-x64

fresh; sed -i 's#(named & (1ull << saveable\[k\])) || ##' "$tmp/t/src/l_x64_frame.c"
grep -qF 'if ((saveable[k] == T_RBX && rbx_base))' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  frame save mutant did not apply'; fail=1; }
expect_fail "a frame that keeps no callee-saved register it uses" test-x64

fresh; sed -i 's#x.below = up(x.below + save_area, 16);#x.below = up(x.below + save_area, 8);#' "$tmp/t/src/l_x64_frame.c"
grep -qF 'x.below = up(x.below + save_area, 8);' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  frame alignment mutant did not apply'; fail=1; }
expect_fail "a frame aligned to 8 bytes, not 16" test-x64

fresh; sed -i 's#if (remember) g_put(w->o, "\\t.cfi_restore_state\\n");#if (false \&\& remember) g_put(w->o, "\\t.cfi_restore_state\\n");#' "$tmp/t/src/l_asm.c"
grep -qF 'if (false && remember) g_put(w->o, "\t.cfi_restore_state\n");' "$tmp/t/src/l_asm.c" || { echo 'mutants: FAIL  restore-state mutant did not apply'; fail=1; }
expect_fail "assembly text whose frame notes stay in the epilogue's state after a return" test-x64

fresh; sed -i 's#p2align 4, 0xcc#p2align 4#' "$tmp/t/src/l_asm.c"
! grep -qF 'p2align 4, 0xcc' "$tmp/t/src/l_asm.c" || { echo 'mutants: FAIL  fill mutant did not apply'; fail=1; }
expect_fail "functions padded with whatever nops each assembler picks" test-x64

fresh; sed -i 's#if (!ms->local || !w.rec\[s\]) continue;#if (!ms->local || w.rec[s]) continue;#' "$tmp/t/src/l_asm.c"
grep -qF 'if (!ms->local || w.rec[s]) continue;' "$tmp/t/src/l_asm.c" || { echo 'mutants: FAIL  record mutant did not apply'; fail=1; }
expect_fail "assembly text without the trap records its code refers to" test-x64

fresh; sed -i 's#if (lea_got) {#if (lea_got \&\& false) {#' "$tmp/t/src/t_x64.c"
grep -qF 'if (lea_got && false) {' "$tmp/t/src/t_x64.c" || { echo 'mutants: FAIL  extern address mutant did not apply'; fail=1; }
expect_fail "an extern's address taken as the address of its GOT slot" test-x64
if [ "$(uname -m)" = x86_64 ] && command -v as >/dev/null 2>&1 && command -v ld >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    expect_fail "an executable calling the address of an extern's GOT slot" test-native
fi

if [ "$(uname -m)" = x86_64 ] && command -v gdb >/dev/null 2>&1 && timeout 60 gdb -batch -nx -iex 'set debuginfod enabled off' -ex run --args /bin/true >/dev/null 2>&1 && command -v as >/dev/null 2>&1 && command -v ld >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    fresh; python3 - "$tmp/t/src/l_asm.c" <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
o = """    case M_CFI_DEF_CFA_REGISTER:
        g_put(w->o, "\\t.cfi_def_cfa_register ");"""
assert s.count(o) == 1
open(p, "w").write(s.replace(o, """    case M_CFI_DEF_CFA_REGISTER:
        return;
        g_put(w->o, "\\t.cfi_def_cfa_register ");"""))
PY
    expect_fail "frame notes without the frame register, seen by gdb" test-native
fi

# The allocation checker stands between the allocator and the text: with parallel moves
# broken, lowend asm refuses @swap's allocation, and says so.
fresh; sed -i 's|            if (!read) pick = k;|            if (!read \|\| true) pick = k;|' "$tmp/t/src/m_moves.c"
if [ -n "$apply" ]; then applied "a broken allocation"
elif (cd "$tmp/t" && make -s build/lowend CC="$cc" >"$tmp/log" 2>&1 && ! build/lowend asm tests/golden/native.gir >/dev/null 2>"$tmp/err") &&
    grep -q '@swap: not compiled: the allocation checker refused' "$tmp/err"; then
    printf 'mutants: ok    a broken allocation stopped by the checker before lowend writes text\n'
else
    printf 'mutants: FAIL  a broken allocation reached lowend asm'"'"'s text\n'; cat "$tmp/err" 2>/dev/null; fail=1
fi

fresh; sed -i 's#if (given && \*given) return from_value(role, machine, given#if (given \&\& *given \&\& !(env \&\& *env)) return from_value(role, machine, given#' "$tmp/t/src/o_tool.c"
grep -qF '!(env && *env)) return from_value(role, machine, given' "$tmp/t/src/o_tool.c" || { echo 'mutants: FAIL  tool order mutant did not apply'; fail=1; }
expect_fail "a tool from the environment beating the path given" test-core

fresh; sed -i 's#(major == want_major && minor < want_minor)#(major == want_major \&\& minor <= want_minor)#' "$tmp/t/src/o_tool.c"
grep -qF 'minor <= want_minor' "$tmp/t/src/o_tool.c" || { echo 'mutants: FAIL  tool version mutant did not apply'; fail=1; }
expect_fail "the oldest tool version lowend takes refused" test-core

fresh; sed -i 's#(char \*)"LC_ALL=C", nullptr#(char *)"LC_ALL=C", (char *)"HOME=/", nullptr#' "$tmp/t/src/o_host.c"
grep -qF '"HOME=/", nullptr' "$tmp/t/src/o_host.c" || { echo 'mutants: FAIL  tool environment mutant did not apply'; fail=1; }
expect_fail "a tool started with more than LC_ALL=C in its environment" test-core

fresh; sed -i 's#{map, "-o"#{"-o"#' "$tmp/t/src/o_tool.c"
grep -qF '{"-o", out' "$tmp/t/src/o_tool.c" || { echo 'mutants: FAIL  prefix map mutant did not apply'; fail=1; }
if command -v as >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1; then
    expect_fail "objects from GNU as holding the working directory" test-core
else
    printf 'mutants: skip  objects holding the working directory (no as and llvm-mc)\n'
fi

fresh; printf '#include "m_ir.h"\n' >>"$tmp/t/src/o_tool.h"
expect_fail "the output layer reading M-IR" test-core

fresh; sed -i 's#if (w->exported && !w->exported\[s\]) return;##' "$tmp/t/src/l_asm.c"
! grep -qF 'w->exported[s]) return;' "$tmp/t/src/l_asm.c" || { echo 'mutants: FAIL  export mutant did not apply'; fail=1; }
if [ "$(uname -m)" = x86_64 ] && command -v as >/dev/null 2>&1 && command -v ld >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    expect_fail "a built module whose every symbol is global" test-native
else
    printf 'mutants: skip  a built module whose every symbol is global (no as, llvm-mc, ld, ld.lld)\n'
fi

fresh; sed -i 's#if (op == G_CALLI \&\& !is_wide(rt) \&\& nb > 0 \&\& nb < 8) {#if (false \&\& op == G_CALLI \&\& nb > 0) {#' "$tmp/t/src/l_x64.c"
grep -qF 'if (false && op == G_CALLI && nb > 0) {' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  calli result mutant did not apply'; fail=1; }
if [ "$(uname -m)" = x86_64 ] && command -v as >/dev/null 2>&1 && command -v ld >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    expect_fail "a narrow result of calli trusted clean (C leaves the bits above it undefined)" test-native
    fresh; sed -i 's#    exit(exit_value);#    exit(exit_value + 1);#' "$tmp/t/tests/rt/rt_min.c"
    grep -qF 'exit(exit_value + 1);' "$tmp/t/tests/rt/rt_min.c" || { echo 'mutants: FAIL  runtime exit mutant did not apply'; fail=1; }
    sed -i 's#^\tsh tests/native_cli.sh .*#\t@true#' "$tmp/t/Makefile" # the generated modules alone must catch it
    grep -qx '	@true' "$tmp/t/Makefile" || { echo 'mutants: FAIL  Makefile mutant did not apply'; fail=1; }
    expect_fail "a runtime exiting with a trap's value plus one, seen by the generated modules" test-native
else
    printf 'mutants: skip  calli results and the runtime exit value (no as, llvm-mc, ld, ld.lld)\n'
fi

# A function marked export is called by C (tests/rt/rt_export.c and .s): its prologue widens
# narrow arguments, its frame keeps the callee-saved registers and the stack's alignment, and
# build makes it global. The simulator sees the first too (lower_test).
fresh; sed -i 's#if (!fl \&\& bytes_of(t) < 8) {#if (false \&\& !fl \&\& bytes_of(t) < 8) {#' "$tmp/t/src/l_x64.c"
grep -qF 'if (false && !fl && bytes_of(t) < 8) {' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  export widening mutant did not apply'; fail=1; }
expect_fail "an exported function trusting the bits above a narrow argument (simulated)" test-core
if [ "$(uname -m)" = x86_64 ] && command -v as >/dev/null 2>&1 && command -v ld >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1 &&
    { command -v gcc >/dev/null 2>&1 || command -v clang >/dev/null 2>&1; }; then
    expect_fail "an exported function trusting the bits above a narrow argument, called by C" test-native
    fresh; sed -i 's#(named & (1ull << saveable\[k\])) || ##' "$tmp/t/src/l_x64_frame.c"
    grep -qF 'if ((saveable[k] == T_RBX && rbx_base))' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  frame save mutant did not apply'; fail=1; }
    expect_fail "a frame that keeps no callee-saved register it uses, called by C" test-native
    fresh; sed -i 's#x.below = up(x.below + save_area, 16);#x.below = up(x.below + save_area, 8);#' "$tmp/t/src/l_x64_frame.c"
    grep -qF 'x.below = up(x.below + save_area, 8);' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  frame alignment mutant did not apply'; fail=1; }
    expect_fail "a frame aligned to 8 bytes, not 16, called by C" test-native
    fresh; sed -i 's#exported\[k\] = g_mod_sym(&m, (g_sym){k})->exported;#exported[k] = false;#' "$tmp/t/src/lowend_main.c"
    grep -qF 'exported[k] = false;' "$tmp/t/src/lowend_main.c" || { echo 'mutants: FAIL  build export mutant did not apply'; fail=1; }
    expect_fail "a build that leaves functions marked export local" test-native
else
    printf 'mutants: skip  functions called by C (no as, llvm-mc, ld, ld.lld, or no C compiler)\n'
fi

# the test front end: its answers catch its own mistakes, and a missing program is not a pass
fresh; sed -i 's|CK(g_b_trapif(&C.b, cmp(G_ICMP_UGE, i, a->len)|CK(g_b_trapif(\&C.b, cmp(G_ICMP_SGE, i, a->len)|' "$tmp/t/tests/mini/mini.c"
grep -qF 'cmp(G_ICMP_SGE, i, a->len)' "$tmp/t/tests/mini/mini.c" || { echo 'mutants: FAIL  front end bounds mutant did not apply'; fail=1; }
expect_fail "a test front end whose index check lets negative indices through" test-mini
fresh; rm "$tmp/t/tests/mini/fresh.mini"
expect_fail "a test front end run with a program missing" test-mini

fresh; sed -i 's#enum { G_ENTRY_SLOT = 16, G_ENTRY_MAX = 64 };#enum { G_ENTRY_SLOT = 8, G_ENTRY_MAX = 64 };#' "$tmp/t/src/g_entry.h"
grep -qF 'G_ENTRY_SLOT = 8,' "$tmp/t/src/g_entry.h" || { echo 'mutants: FAIL  entry slot mutant did not apply'; fail=1; }
expect_fail "an entry reading its arguments 8 bytes apart" test-core

fresh; sed -i 's#define PROBE_OVER 2048u#define PROBE_OVER 8192u#' "$tmp/t/src/l_x64_frame.c"
grep -qF 'PROBE_OVER 8192u' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  frame probe mutant did not apply'; fail=1; }
expect_fail "frames of up to 8 KiB dropped at once, stepping over the guard page" test-x64

fresh; sed -i 's#save_at(k) - 16); /\* the frame#save_at(k) - 8); /* the frame#' "$tmp/t/src/l_x64_frame.c"
grep -qF 'save_at(k) - 8); /* the frame' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  frame note mutant did not apply'; fail=1; }
expect_fail "frame notes that put the saved registers eight bytes off" test-x64

fresh; sed -i '/T_X64_POP, 8, (const m_opnd\[\]){m_preg(T_RBP, M_DEF)}/d' "$tmp/t/src/l_x64_frame.c"
! grep -qF 'T_X64_POP, 8, (const m_opnd[]){m_preg(T_RBP, M_DEF)}' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  epilogue mutant did not apply'; fail=1; }
expect_fail "an epilogue that does not pop rbp" test-x64

fresh; sed -i 's#    uint64_t save_area = x.win ? 0 : up(8ull \* x.nsaved, 16);#    uint64_t save_area = x.win ? 0 : 8ull * x.nsaved;#' "$tmp/t/src/l_x64_frame.c"
grep -qF 'uint64_t save_area = x.win ? 0 : 8ull * x.nsaved;' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  save area mutant did not apply'; fail=1; }
expect_fail "a save area not rounded to 16, which moves the slots below it off their alignment" test-x64

# Arguments past the sixth: read 8 bytes off, the outgoing area not kept, passed in reverse,
# the outgoing area never grown past one word, or not kept below the aligned slots.
fresh; sed -i 's#            x->off\[k\] = 16;#            x->off[k] = 24;#' "$tmp/t/src/l_x64_frame.c"
grep -qF 'x->off[k] = 24;' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  incoming-area mutant did not apply'; fail=1; }
expect_fail "incoming stack arguments read 8 bytes above where the caller put them" test-x64
fresh; sed -i 's#            else x->out = up(sl->size, 16);#            else x->out = 0;#' "$tmp/t/src/l_x64_frame.c"
grep -qF 'else x->out = 0;' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  outgoing-area mutant did not apply'; fail=1; }
expect_fail "no room kept for the outgoing stack arguments" test-x64
fresh; sed -i 's#mem_at(x, M_NONE, M_NONE, x->in, (int32_t)(cv(x)->shadow + 8 \* at))#mem_at(x, M_NONE, M_NONE, x->in, (int32_t)(cv(x)->shadow + 8 * (nst - 1 - at)))#' "$tmp/t/src/l_x64.c"
grep -qF '8 * (nst - 1 - at))' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  argument-order mutant did not apply'; fail=1; }
expect_fail "stack arguments taken in reverse order" test-x64
fresh; sed -i 's#    if (ms->size < end) ms->size = end;#    if (ms->size < 8 \&\& ms->size < end) ms->size = end;#' "$tmp/t/src/l_x64.c"
grep -qF 'if (ms->size < 8 && ms->size' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  outgoing-size mutant did not apply'; fail=1; }
expect_fail "the argument areas never grown past one word" test-x64
fresh; sed -i '/        drop(x, b, x->out); \/\* the outgoing area below the aligned slots \*\//d' "$tmp/t/src/l_x64_frame.c"
grep -qF 'the outgoing area below the aligned slots' "$tmp/t/src/l_x64_frame.c" && { echo 'mutants: FAIL  aligned outgoing-area mutant did not apply'; fail=1; }
expect_fail "no room kept for the outgoing stack arguments below the aligned slots" test-x64

# A narrow argument to an extern: a sign extension passed zero-extended, and the other way.
fresh; sed -i 's#(nb == 1 ? T_X64_MOVSB : T_X64_MOVSW) :#(nb == 1 ? T_X64_MOVZB : T_X64_MOVZW) :#' "$tmp/t/src/l_x64.c"
grep -qF '(nb == 1 ? T_X64_MOVZB : T_X64_MOVZW) : (nb == 1 ? T_X64_MOVZB' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  sext mutant did not apply'; fail=1; }
expect_fail "a signed char argument to an extern passed zero-extended" test-x64
fresh; sed -i 's#: (nb == 1 ? T_X64_MOVZB : T_X64_MOVZW);#: (nb == 1 ? T_X64_MOVSB : T_X64_MOVSW);#' "$tmp/t/src/l_x64.c"
grep -qF ': (nb == 1 ? T_X64_MOVSB : T_X64_MOVSW);' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  zext mutant did not apply'; fail=1; }
expect_fail "an unsigned char argument to an extern passed sign-extended" test-x64

# Traps: records shared by code alone (the place lost), a cold block for every check, cold
# blocks no longer cold after allocation.
fresh; sed -i 's#h = (h ^ d\[k\].to) \* 16777619u;#h += 0;#; s#ms->dist\[k\].at == d\[k\].at \&\& ms->dist\[k\].to == d\[k\].to;#ms->dist[k].at == d[k].at;#' "$tmp/t/src/l_common.c"
grep -qF 'h += 0;' "$tmp/t/src/l_common.c" && grep -qF 'same = ms->dist[k].at == d[k].at;' "$tmp/t/src/l_common.c" || { echo 'mutants: FAIL  record mutant did not apply'; fail=1; }
expect_fail "trap records shared by the line alone, the reason and the names lost" test-x64
exact_mutant "trap records shared whatever the line" src/l_common.c 'put32(rec + 8, li->line);' 'put32(rec + 8, 1);' test-x64
exact_mutant "reasons and names of trap records stored again" src/l_common.c 'if (same) return' 'if (same && nd) return' test-x64
exact_mutant "a trap record without its function" src/l_common.c 'if (fn && !failed(x))' 'if (false && fn)' test-x64
exact_mutant "a trap record whose names no text holds" src/l_asm.c 'w->rec[ms->dist[d].to] = true;' 'w->rec[ms->dist[d].to] |= d == 0;' test-x64
exact_mutant "distances in a trap record from another record" src/l_asm.c 'g_putn(out, ms->name, ms->len);
            g_put(out, "\n");' 'g_putn(out, to->name, to->len);
            g_put(out, "\n");' test-x64
exact_mutant "runtime: a distance read without its sign" src/rt/trap.gir '  %far: i32, $a = load %p, $s align=4
  %d: i64 = sext %far' '  %far: i32, $a = load %p, $s align=4
  %d: i64 = zext %far' test-core
exact_mutant "runtime: a line without its first digit" src/rt/trap.gir '    %done: i1 = icmp.eq %q, %zero' '    %done: i1 = icmp.ult %q, %ten' test-core
exact_mutant "runtime: a place looked for where there is none" src/rt/trap.gir '%placed: i1 = icmp.ne %file, %none' '%placed: i1 = icmp.ne %len, %none' test-core
exact_mutant "--no-places: the places left in" src/api.c 'if (o->no_places) g_mod_no_places(m);' '' test-core
fresh; sed -i 's#    if (r->func == x->f->sym) cold = r->cold;##' "$tmp/t/src/l_common.c"
grep -qF 'cold = r->cold;' "$tmp/t/src/l_common.c" && { echo 'mutants: FAIL  cold-sharing mutant did not apply'; fail=1; }
expect_fail "a cold block for every trap check, none shared" test-x64
fresh; sed -i '/m_func_block(x.f2, b)->cold = m_func_block(f, b)->cold;/d' "$tmp/t/src/m_alloc.c"
grep -qF 'm_func_block(x.f2, b)->cold' "$tmp/t/src/m_alloc.c" && { echo 'mutants: FAIL  cold-copy mutant did not apply'; fail=1; }
expect_fail "allocation that forgets which blocks are cold" test-x64

# Floats: fmin taking +0 over -0, fcvt.s's lower bound one float off (MIN itself the least
# allowed), une without the unordered flag, a checker that lets a float move name an integer
# register.
fresh; sed -i 's#fop(x, mn ? T_X64_ORP : T_X64_ANDP, w, a, b)#fop(x, T_X64_ANDP, w, a, b)#' "$tmp/t/src/l_x64.c"
grep -qF 'fop(x, T_X64_ANDP, w, a, b)' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  fmin mutant did not apply'; fail=1; }
expect_fail "fmin of -0 and +0 giving +0" test-x64
fresh; sed -i 's#bool gt = !sg || N <= (w == 4 ? 24u : 53u);#bool gt = !sg;#' "$tmp/t/src/l_x64.c"
grep -qF 'bool gt = !sg;' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  fcvt bound mutant did not apply'; fail=1; }
expect_fail "fcvt.s trapping on a value between MIN - 1 and MIN" test-x64
fresh; sed -i 's#case G_FCMP_UNE: \*cc = T_CC_NE, \*cc2 = T_CC_P; break;#case G_FCMP_UNE: *cc = T_CC_NE; break;#' "$tmp/t/src/l_x64.c"
grep -qF 'case G_FCMP_UNE: *cc = T_CC_NE; break;' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  une mutant did not apply'; fail=1; }
expect_fail "fcmp.une false for a NaN" test-x64
fresh; sed -i 's#c->t->pregs\[p->reg\].cls != d->ops\[k\].cls)#c->t->pregs[p->reg].cls != d->ops[k].cls \&\& false)#' "$tmp/t/src/m_check.c"
grep -qF 'cls && false)' "$tmp/t/src/m_check.c" || { echo 'mutants: FAIL  checker class mutant did not apply'; fail=1; }
expect_fail "an allocation checker that takes a float move into an integer register" test-x64

# Floats and C: an extern's float arguments passed from xmm1, its float result read from xmm1,
# the test runtime spelling a subnormal with the exponent one off.
fresh; sed -i 's#^            ops\[k++\] = m_fixed(U(r), ap->at\[0\]);$#            ops[k++] = m_fixed(U(r), ap->at[0] + (in_xmm(ap->t) ? 1 : 0));#' "$tmp/t/src/l_x64.c"
[ "$(grep -cF 'ap->at[0] + (in_xmm(ap->t) ? 1 : 0)' "$tmp/t/src/l_x64.c")" = 1 ] || { echo 'mutants: FAIL  extern float argument mutant did not apply'; fail=1; }
expect_fail "an extern's float arguments passed from xmm1" test-x64
fresh; sed -i '/^static bool lower_c_call/,/^}/ s#^                ops\[k++\] = m_fixed(D(r), T_XMM0 + nfr++);$#                ops[k++] = m_fixed(D(r), T_XMM0 + 1 + nfr++);#' "$tmp/t/src/l_x64.c"
[ "$(grep -c 'T_XMM0 + 1 + nfr++' "$tmp/t/src/l_x64.c")" = 1 ] || { echo 'mutants: FAIL  extern float result mutant did not apply'; fail=1; }
expect_fail "an extern's float result read from xmm1" test-x64
fresh; sed -i 's#int exp = e == 0 ? 1 - bias : (int)e - bias;#int exp = e == 0 ? -bias : (int)e - bias;#' "$tmp/t/tests/rt/rt_min.c"
grep -qF '? -bias :' "$tmp/t/tests/rt/rt_min.c" || { echo 'mutants: FAIL  subnormal spelling mutant did not apply'; fail=1; }
expect_fail "a test runtime that spells a subnormal with its exponent one off" test-native

# Atomics: xadd and cmpxchg written without lock, a seq_cst store as a plain mov, a seq_cst
# fence dropped (the golden text sees each), the simulator's failing cmpxchg writing the new
# value (lowered code against the interpreter sees it), and lock dropped under threads (only
# the executables see it).
fresh; sed -i 's/if (in->op != T_X64_XCHGM) g_put(o, "lock ");//' "$tmp/t/src/t_x64.c"
grep -qF 'g_put(o, "lock ")' "$tmp/t/src/t_x64.c" && { echo 'mutants: FAIL  lock mutant did not apply'; fail=1; }
expect_fail "lock xadd and lock cmpxchg written without lock" test-x64
fresh; sed -i 's/^        if (ni->sub == G_ORDER_SEQ_CST) {$/        if (false) {/' "$tmp/t/src/l_x64.c"
grep -q '^        if (false) {$' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  seq_cst store mutant did not apply'; fail=1; }
expect_fail "a seq_cst store written as a plain mov" test-x64
fresh; sed -i 's/^        if (ni->sub == G_ORDER_SEQ_CST) emit(x, T_X64_MFENCE, 0, 0, nullptr, 0);$//' "$tmp/t/src/l_x64.c"
grep -q 'T_X64_MFENCE' "$tmp/t/src/l_x64.c" && { echo 'mutants: FAIL  mfence mutant did not apply'; fail=1; }
expect_fail "a seq_cst fence dropped" test-x64
fresh; sed -i 's/^            out\[nout++\] = (wr){3, w, mv, false, false, 0, false};$/            out[nout++] = (wr){3, w, nv, false, false, 0, false};/' "$tmp/t/tests/m_sim.c"
grep -q '(wr){3, w, mv,' "$tmp/t/tests/m_sim.c" && { echo 'mutants: FAIL  simulator cmpxchg mutant did not apply'; fail=1; }
expect_fail "a simulator whose failing cmpxchg stores the new value" test-x64
fresh; sed -i 's/if (in->op != T_X64_XCHGM) g_put(o, "lock ");//' "$tmp/t/src/t_x64.c"
expect_fail "lock dropped, under threads" test-native

# 128-bit shifts: a simulator that masks shld's and shrd's count to five bits (the CPU sees it).
fresh; sed -i 's/^        unsigned n = (unsigned)(b \& 63);$/        unsigned n = (unsigned)(b \& 31);/' "$tmp/t/tests/m_sim.c"
grep -q '(b & 31);$' "$tmp/t/tests/m_sim.c" || { echo 'mutants: FAIL  shld count mutant did not apply'; fail=1; }
expect_fail "a simulator that masks the count of shld and shrd to five bits" test-x64

# i128: the high half added without the carry, a shift left that ignores bit 6 of its count.
fresh; sed -i 's/uint32_t hi = carry_op(x, sub ? T_X64_SBB : T_X64_ADC, ah, bh, f1, f2);/uint32_t hi = two_fl(x, sub ? T_X64_SUB : T_X64_ADD, 8, ah, bh, 8, f2);/' "$tmp/t/src/l_x64.c"
grep -q 'carry_op(x, sub ? T_X64_SBB' "$tmp/t/src/l_x64.c" && { echo 'mutants: FAIL  adc mutant did not apply'; fail=1; }
expect_fail "an i128 add whose high half drops the carry" test-x64
fresh; sed -i 's/^            hi = pick8(x, T_CC_NE, fl, h1, l1);$/            hi = h1;/' "$tmp/t/src/l_x64.c"
grep -q '^            hi = h1;$' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  i128 shift mutant did not apply'; fail=1; }
expect_fail "an i128 shift left that ignores bit 6 of its count" test-x64
fresh; sed -i 's/th = carry_op(x, T_X64_SBB, rh, bh, f4, f5);/th = two_fl(x, T_X64_SUB, 8, rh, bh, 8, f5);/' "$tmp/t/src/l_x64.c"
grep -q 'th = two_fl(x, T_X64_SUB, 8, rh, bh, 8, f5);' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  i128 division mutant did not apply'; fail=1; }
expect_fail "an i128 division loop that compares without the borrow of the low half" test-x64
fresh; sed -i 's/        uint32_t e = sg ? two_imm(x, T_X64_SAR, 8, w\[1\], 63) : kreg(x, 8, 0)/        uint32_t e = kreg(x, 8, 0)/' "$tmp/t/src/l_x64.c"
grep -q 'uint32_t e = kreg(x, 8, 0), fl' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  i128 mulo mutant did not apply'; fail=1; }
expect_fail "an i128 mulo.s that takes a negative product's high half as overflow" test-x64
fresh; sed -i 's|kreg(x, 8, 65), lz, 8)|kreg(x, 8, 64), lz, 8)|' "$tmp/t/src/l_x64.c"
grep -q 'kreg(x, 8, 64), lz, 8)' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  i128 itof mutant did not apply'; fail=1; }
expect_fail "an i128 itof that keeps 64 bits, the top one read as a sign" test-x64
fresh; sed -i 's/            if (!place(x, true, np, more, node, &mo)) return false;/            if (!place(x, true, np + 1, more, node, \&mo)) return false;/' "$tmp/t/src/l_x64.c"
grep -q 'np + 1, more, node' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  result place mutant did not apply'; fail=1; }
expect_fail "a callee that writes its results past the registers one place up" test-x64
fresh; sed -i 's/^T_OP(TAILJMP,  "jmp",    TX_TAILJMP, 0, 0,                 M_IF_TERM | M_IF_RET, /T_OP(TAILJMP,  "jmp",    TX_TAILJMP, 0, 0,                 M_IF_TERM | M_IF_CALL,/' "$tmp/t/src/t_x64_ops.inc"
grep -q 'TX_TAILJMP, 0, 0,                 M_IF_TERM | M_IF_CALL,' "$tmp/t/src/t_x64_ops.inc" || { echo 'mutants: FAIL  tail jump row mutant did not apply'; fail=1; }
expect_fail "a tail jump the frame does not take its epilogue before" test-x64
fresh; sed -i 's/            if (!place(x, tail, nst, more, n, &mo)) return false;/            if (!place(x, false, nst, more, n, \&mo)) return false;/' "$tmp/t/src/l_x64.c"
grep -q 'place(x, false, nst, more, n, &mo)' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  tail argument mutant did not apply'; fail=1; }
expect_fail "a tail jump writing its stack arguments where a call would" test-x64
fresh; sed -i 's/        if (nst > room) return refuse(x, n, L_WHY_TAIL_ROOM);/        if (nst > room + 1) return refuse(x, n, L_WHY_TAIL_ROOM);/' "$tmp/t/src/l_x64.c"
grep -q 'nst > room + 1' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  tail room mutant did not apply'; fail=1; }
expect_fail "a tail jump that passes one stack place more than it was given" test-x64
fresh; sed -i 's/        if (clob >> r & 1) block(x, r, m_pos(s, 1), m_pos(s, 3), M_NONE, M_NONE);/        (void)clob;/' "$tmp/t/src/m_scan.c"
grep -q '        (void)clob;' "$tmp/t/src/m_scan.c" || { echo 'mutants: FAIL  scan clobber mutant did not apply'; fail=1; }
expect_fail "a linear scan that keeps values across a call in registers the call destroys" test-x64
fresh; sed -i 's/            x->scratch\[i\] = avail_all;/            x->scratch[i] = avail_all \& 0;/' "$tmp/t/src/m_scan.c"
grep -q '            x->scratch\[i\] = avail_all & 0;' "$tmp/t/src/m_scan.c" || { echo 'mutants: FAIL  scan scratch mutant did not apply'; fail=1; }
expect_fail "a linear scan that keeps no scratch registers free for spilled operands" test-x64
fresh; sed -i 's/^    if (i == M_NONE) return true;$/    return true;/' "$tmp/t/src/m_scan.c"
grep -q '^    return true;$' "$tmp/t/src/m_scan.c" || { echo 'mutants: FAIL  scan reuse mutant did not apply'; fail=1; }
expect_fail "a linear scan that lets a two-address def take another operand's register" test-x64
fresh; sed -i 's/^            block(x, o->fixed, p, m_pos(s, 4), o->reg, M_NONE);$/            (void)p;/' "$tmp/t/src/m_scan.c"
grep -q '^            (void)p;$' "$tmp/t/src/m_scan.c" || { echo 'mutants: FAIL  scan fixed def mutant did not apply'; fail=1; }
expect_fail "a linear scan that leaves a value in a register an instruction's fixed def writes" test-x64
fresh; sed -i 's/        if (swap != M_NONE \&\& int_or_slot(m->target, c.dst) \&\& int_or_slot(m->target, c.src) \&\& c.dst.kind == M_LOC_REG \&\&/        if (swap != M_NONE \&\& c.dst.kind == M_LOC_REG \&\&/' "$tmp/t/src/m_moves.c"
grep -q '        if (swap != M_NONE && c.dst.kind == M_LOC_REG &&$' "$tmp/t/src/m_moves.c" || { echo 'mutants: FAIL  float swap mutant did not apply'; fail=1; }
expect_fail "parallel moves that swap float registers with the integer swap" test-x64

# SysV AMD64 C ABI: 8 targeted mutants covering struct classification, register
# reversion, MEMORY sret %rax return, unaligned packed fields, 16-byte stack alignment,
# NO_CLASS tail, calli.c sext, and exact-byte narrow-tail struct loads.
fresh; sed -i 's#if (a == SYSV_INT || b == SYSV_INT) return SYSV_INT;#if (a == SYSV_INT || b == SYSV_INT) return SYSV_SSE;#' "$tmp/t/src/l_x64.c"
grep -qF 'if (a == SYSV_INT || b == SYSV_INT) return SYSV_SSE;' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  sysv merge mutant did not apply'; fail=1; }
expect_fail "SysV merging INTEGER and SSE to SSE" test-x64

fresh; sed -i 's#stk_off += (ap->si.size + 7) & ~7ull;#stk_off += (ap->si.size + 7) \& ~7ull; cu.ni = 6;#' "$tmp/t/src/l_x64.c"
[ "$(grep -c 'stk_off += (ap->si.size + 7) & ~7ull; cu.ni = 6;' "$tmp/t/src/l_x64.c")" = 1 ] || { echo 'mutants: FAIL  sysv reversion mutant did not apply'; fail=1; }
expect_fail "SysV dropping register reversion on spilled arguments" test-x64

fresh; sed -i 's#E(x, RET, 0, 0, m_fixed(U(x->cabi_sret_reg), T_RAX));#emit(x, T_X64_RET, 0, 0, nullptr, 0);#' "$tmp/t/src/l_x64.c"
grep -qF 'emit(x, T_X64_RET, 0, 0, nullptr, 0);' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  sysv sret rax mutant did not apply'; fail=1; }
expect_fail "SysV MEMORY sret not returning hidden pointer in rax (simulated)" test-x64
if [ "$(uname -m)" = x86_64 ] && command -v as >/dev/null 2>&1 && command -v ld >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    expect_fail "SysV MEMORY sret not returning hidden pointer in rax (native)" test-native
fi

fresh; sed -i 's#if (f->off % falign != 0) {#if (false \&\& f->off % falign != 0) {#' "$tmp/t/src/l_x64.c"
grep -qF 'if (false && f->off % falign != 0) {' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  sysv unaligned mutant did not apply'; fail=1; }
expect_fail "SysV ignoring unaligned packed struct fields" test-x64

fresh; sed -i '/^static bool lower_c_call/,/^}/ s#stk_off = (stk_off + 15) & ~15ull;#stk_off = (stk_off + 7) \& ~7ull;#' "$tmp/t/src/l_x64.c"
[ "$(grep -c 'stk_off = (stk_off + 7) & ~7ull;' "$tmp/t/src/l_x64.c")" = 3 ] || { echo 'mutants: FAIL  sysv i128 stack align mutant did not apply'; fail=1; }
expect_fail "SysV dropping 16-byte stack alignment for i128" test-x64

fresh; sed -i 's#if (out->cls\[eb\] == SYSV_INT) out->nint++;#if (out->cls[eb] != SYSV_SSE) { out->cls[eb] = SYSV_INT; out->nint++; }#' "$tmp/t/src/l_x64.c"
grep -qF 'if (out->cls[eb] != SYSV_SSE) { out->cls[eb] = SYSV_INT; out->nint++; }' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  sysv NO_CLASS mutant did not apply'; fail=1; }
expect_fail "SysV NO_CLASS eightbyte consuming an integer register" test-x64

fresh; sed -i 's#is_calli ? (pabi && pi < ft->nparams ? pabi\[pi\].ext : G_EXT_NONE)#is_calli ? G_EXT_ZERO#' "$tmp/t/src/l_x64.c"
grep -qF 'is_calli ? G_EXT_ZERO' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  calli.c sext mutant did not apply'; fail=1; }
expect_fail "calli.c passing sext argument zero-extended (simulated)" test-x64
if [ "$(uname -m)" = x86_64 ] && command -v as >/dev/null 2>&1 && command -v ld >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1 &&
    command -v clang >/dev/null 2>&1; then
    expect_fail "calli.c passing sext argument zero-extended (native clang)" test-native
fi

fresh; sed -i '/^static uint32_t load_eb_int/,/^}/ s#unsigned w = rem >= 8 ? 8 : rem >= 4 ? 4 : rem >= 2 ? 2 : 1;#unsigned w = rem >= 1 ? 8 : 8;#' "$tmp/t/src/l_x64.c"
[ "$(grep -c 'unsigned w = rem >= 1 ? 8 : 8;' "$tmp/t/src/l_x64.c")" = 1 ] || { echo 'mutants: FAIL  sysv narrow-tail over-read mutant did not apply'; fail=1; }
expect_fail "SysV narrow-tail struct load over-reading past size (simulated)" test-x64
if [ "$(uname -m)" = x86_64 ] && command -v as >/dev/null 2>&1 && command -v ld >/dev/null 2>&1 && command -v llvm-mc >/dev/null 2>&1 && command -v ld.lld >/dev/null 2>&1; then
    expect_fail "SysV narrow-tail struct load over-reading past size (native guard page)" test-native
fi

# Preserve_none clobber tracking, frame clobber saving, and g_pass verify_each.
fresh; sed -i 's#T_OP(CALL_PN,  "call",   TX_CALL,    0, 0,                 M_IF_CALL,                M_FL_CLOBBERS,      0,        0,     o_sym,       CALLER_SAVED_PN)#T_OP(CALL_PN,  "call",   TX_CALL,    0, 0,                 M_IF_CALL,                M_FL_CLOBBERS,      0,        0,     o_sym,       CALLER_SAVED)#' "$tmp/t/src/t_x64_ops.inc"
grep -qF 'T_OP(CALL_PN,  "call",   TX_CALL,    0, 0,                 M_IF_CALL,                M_FL_CLOBBERS,      0,        0,     o_sym,       CALLER_SAVED)' "$tmp/t/src/t_x64_ops.inc" || { echo 'mutants: FAIL  CALL_PN clobber mutant did not apply'; fail=1; }
expect_fail "CALL_PN missing r12..r15 clobbers" test-x64

fresh; sed -i 's#if (d) named |= d->clobbers;#if (false \&\& d) named |= d->clobbers;#' "$tmp/t/src/l_x64_frame.c"
grep -qF 'if (false && d) named |= d->clobbers;' "$tmp/t/src/l_x64_frame.c" || { echo 'mutants: FAIL  frame clobber save mutant did not apply'; fail=1; }
expect_fail "frame scan ignoring callee clobbers on SysV boundary" test-x64

fresh; sed -i 's#if (eff.verify_each) {#if (false \&\& eff.verify_each) {#' "$tmp/t/src/g_pass.c"
grep -qF 'if (false && eff.verify_each) {' "$tmp/t/src/g_pass.c" || { echo 'mutants: FAIL  g_pass verify_each mutant did not apply'; fail=1; }
expect_fail "g_pass skipping verify_each after a modifying pass" test-core

# Aegraph and mem pass mutants (3 each).
fresh; sed -i 's#if (args\[0\] == args\[1\]) return ae_const_int(x, ty, (u128){0, 0}, loc);#if (args[0] == args[1]) return ae_const_int(x, ty, (u128){1, 0}, loc);#' "$tmp/t/src/g_pass_aegraph.c"
grep -qF 'if (args[0] == args[1]) return ae_const_int(x, ty, (u128){1, 0}, loc);' "$tmp/t/src/g_pass_aegraph.c" || { echo 'mutants: FAIL  aegraph sub_self mutant did not apply'; fail=1; }
expect_fail "aegraph folding sub(x, x) to 1 instead of 0" test-core

fresh; sed -i 's#bool pinned = (flags & G_NF_NT) != 0;#bool pinned = false;#' "$tmp/t/src/g_pass_aegraph.c"
grep -qF 'bool pinned = false;' "$tmp/t/src/g_pass_aegraph.c" || { echo 'mutants: FAIL  aegraph pin_nt mutant did not apply'; fail=1; }
expect_fail "aegraph allowing .nt op to hoist out of its guard" test-core

fresh; sed -i 's#uint32_t sh = ae_const_int(x, ty, (u128){(uint64_t)pk, 0}, loc);#uint32_t sh = ae_const_int(x, ty, (u128){(uint64_t)(pk + 1), 0}, loc);#' "$tmp/t/src/g_pass_aegraph.c"
grep -qF '(uint64_t)(pk + 1)' "$tmp/t/src/g_pass_aegraph.c" || { echo 'mutants: FAIL  aegraph mul_pow2 mutant did not apply'; fail=1; }
expect_fail "aegraph mul(x, 2^k) shifting by k+1" test-core

fresh; sed -i 's#si->escaping = true;#si->escaping = false;#' "$tmp/t/src/g_pass_mem.c"
grep -qF 'si->escaping = false;' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  mem escape mutant did not apply'; fail=1; }
expect_fail "mem treating call-escaped slot as non-escaping" test-core

fresh; sed -i 's#if (best == cur) return false;#if (best == cur) return true;#' "$tmp/t/src/g_pass_mem.c"
grep -qF 'if (best == cur) return true;' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  mem sret zero mutant did not apply'; fail=1; }
expect_fail "mem omitting memset 0 on partial sret direct init" test-core

fresh; sed -i 's#invalidated = true;#invalidated = false;#' "$tmp/t/src/g_pass_mem.c"
grep -qF 'invalidated = false;' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  mem memcpy fwd invalidate mutant did not apply'; fail=1; }
expect_fail "mem memcpy load forwarding ignoring intervening store" test-core

# Instruction selection (isel) and the checker's swaps.
fresh; sed -i 's#mm\.scale = (uint8_t)(1u << sh);#mm.scale = (uint8_t)(1u << (sh ? sh - 1 : 0));#' "$tmp/t/src/l_x64.c"
grep -qF 'mm.scale = (uint8_t)(1u << (sh ? sh - 1 : 0));' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  isel scale mutant did not apply'; fail=1; }
expect_fail "an address index scaled by half" test-isel

fresh; sed -i 's#        sh += s;#        sh += s; disp += s ? 0 : k;#' "$tmp/t/src/l_x64.c"
grep -qF '        sh += s; disp += s ? 0 : k;' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  isel displacement mutant did not apply'; fail=1; }
expect_fail "an address displacement added twice" test-isel

fresh; sed -i 's#{0, 1, 4, 5, 2, 3, 8, 9, 6, 7}#{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}#' "$tmp/t/src/l_x64.c"
grep -qF '{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  isel swapped predicate mutant did not apply'; fail=1; }
expect_fail "a comparison turned round without its predicate" test-isel

fresh; sed -i 's#unsigned w = sgn \&\& bytes_of(t) < 4 ? (unsigned)bytes_of(t) : opw(t);#unsigned w = opw(t);#' "$tmp/t/src/l_x64.c"
grep -qF 'unsigned w = opw(t);' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  isel narrow compare mutant did not apply'; fail=1; }
expect_fail "a signed narrow comparison with an immediate at 32 bits" test-isel

fresh; sed -i 's#if (kind == LZ_CONST \&\& x->kb\[v\] == x->b) return x->vmap\[v\];#if (kind == LZ_CONST \&\& x->kb[v] != M_NONE) return x->vmap[v];#' "$tmp/t/src/l_x64.c"
grep -qF 'if (kind == LZ_CONST && x->kb[v] != M_NONE) return x->vmap[v];' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  isel constant block mutant did not apply'; fail=1; }
expect_fail "a constant register used outside its block" test-isel

fresh; sed -i 's#if (!x->isel || x->uses\[o\] != 1) return false;#if (!x->isel) return false;#' "$tmp/t/src/l_common.c"
grep -qF 'if (!x->isel) return false;' "$tmp/t/src/l_common.c" || { echo 'mutants: FAIL  isel overflow uses mutant did not apply'; fail=1; }
expect_fail "an overflow bit with other uses left in the flags" test-isel

fresh; sed -i 's#if (l\[2\] != l\[0\] || l\[3\] != l\[1\]) bad(#if (false \&\& l[2] != l[0]) bad(#' "$tmp/t/src/m_check.c"
grep -qF 'if (false && l[2] != l[0]) bad(' "$tmp/t/src/m_check.c" || { echo 'mutants: FAIL  m_check swap mutant did not apply'; fail=1; }
expect_fail "the allocation checker taking a swap that writes other registers" test-x64

# Block layout.
fresh; sed -i 's#            in->cc ^= 1; /\*#            in->cc ^= 0; /*#' "$tmp/t/src/l_layout.c"
grep -qF 'in->cc ^= 0;' "$tmp/t/src/l_layout.c" || { echo 'mutants: FAIL  layout condition mutant did not apply'; fail=1; }
expect_fail "a branch turned round without its condition" test-isel

fresh; sed -i 's#while (i != M_NONE \&\& l_noop_move(mt, f, m_func_inst(f, i)))#while (i != M_NONE \&\& m_func_inst(f, i)->next != M_NONE)#' "$tmp/t/src/l_layout.c"
grep -qF 'while (i != M_NONE && m_func_inst(f, i)->next != M_NONE)' "$tmp/t/src/l_layout.c" || { echo 'mutants: FAIL  layout threading mutant did not apply'; fail=1; }
expect_fail "a jump past a block that does something" test-isel

fresh; sed -i 's#if (o \&\& n < 2) x->succ#if (o \&\& n < 1) x->succ#' "$tmp/t/src/l_layout.c"
grep -qF 'if (o && n < 1) x->succ' "$tmp/t/src/l_layout.c" || { echo 'mutants: FAIL  layout successor mutant did not apply'; fail=1; }
expect_fail "a block the entry reaches left unwritten" test-isel

fresh; sed -i 's#m_func_block(f, b)->cold != (pass == 2)#pass == 2#' "$tmp/t/src/l_layout.c"
grep -qF '(pass && pass == 2)' "$tmp/t/src/l_layout.c" || { echo 'mutants: FAIL  layout cold mutant did not apply'; fail=1; }
expect_fail "cold blocks written among the others" test-isel

# Linear-scan quality, m_check multi-value/remat, and asm no-op move mutants.
fresh; sed -i 's#uint64_t nw = e\[x\] & c->tmp\[x\];#uint64_t nw = e[x] | c->tmp[x];#' "$tmp/t/src/m_check.c"
grep -qF 'uint64_t nw = e[x] | c->tmp[x];' "$tmp/t/src/m_check.c" || { echo 'mutants: FAIL  m_check join union mutant did not apply'; fail=1; }
expect_fail "m_check joining block entry bitsets with union instead of intersection" test-x64

fresh; sed -i 's#ki->imm == imm2 &&#(ki->imm == imm2 || true) \&\&#' "$tmp/t/src/m_check.c"
grep -qF '(ki->imm == imm2 || true) &&' "$tmp/t/src/m_check.c" || { echo 'mutants: FAIL  m_check remat imm mutant did not apply'; fail=1; }
expect_fail "m_check ignoring immediate value on constant rematerialisation" test-x64

fresh; sed -i 's#m_imm(ri->imm),#m_imm(ri->imm + 1),#' "$tmp/t/src/m_scan.c"
grep -qF 'm_imm(ri->imm + 1),' "$tmp/t/src/m_scan.c" || { echo 'mutants: FAIL  m_scan remat imm mutant did not apply'; fail=1; }
expect_fail "m_scan rematerialising immediate constant off by one" test-x64

fresh; sed -i 's#return in->width == 8 ||#return in->width >= 4 ||#' "$tmp/t/src/l_layout.c"
grep -qF 'return in->width >= 4 ||' "$tmp/t/src/l_layout.c" || { echo 'mutants: FAIL  asm noop movl mutant did not apply'; fail=1; }
expect_fail "the writer dropping 4-byte movl self-move (breaks zero-extension)" test-x64

# The verifier with each of its rules turned off in turn: its rejection tests must notice.
fresh
rules=$(sed -n '/^#define G_VRULES/,/^$/s/^    X(\([A-Z_0-9]*\), *".*/\1/p' src/g_ir.h)
cp "$tmp/t/src/g_verify.c" "$tmp/g_verify.c"
nrules=0; missed=0
for r in $rules; do
    nrules=$((nrules + 1)); mine && [ -z "$apply" ] || continue
    { printf '#define G_VERIFY_OFF G_VR_%s\n' "$r"; cat "$tmp/g_verify.c"; } >"$tmp/t/src/g_verify.c"
    if ! (cd "$tmp/t" && make -s build/tests/verify_test CC="$cc" >"$tmp/log" 2>&1); then
        printf 'mutants: FAIL  the verifier without rule %s did not build\n' "$r"
        tail -n 20 "$tmp/log"
        fail=1; missed=$((missed + 1))
        continue
    fi
    if (cd "$tmp/t" && LOWEND_FUZZ_COUNT=0 build/tests/verify_test tests/golden/examples.gir >>"$tmp/log" 2>&1); then
        printf 'mutants: FAIL  the verifier without rule %s was not caught\n' "$r"; fail=1; missed=$((missed + 1))
    fi
done
if [ "$nrules" -lt 30 ]; then
    printf 'mutants: FAIL  found only %s verifier rules\n' "$nrules"; fail=1
elif [ "$missed" -eq 0 ] && [ -z "$apply" ]; then
    printf 'mutants: ok    each of the %s verifier rules turned off caught (part %s)\n' "$nrules" "$part"
fi

# The M-IR verifier the same way: each rule off in turn must fail its rejection tests.
fresh
mrules=$(sed -n '/^#define M_VRULES/,/^$/s/^    X(\([A-Z_0-9]*\), *".*/\1/p' src/m_ir.h)
cp "$tmp/t/src/m_verify.c" "$tmp/m_verify.c"
nmrules=0; mmissed=0
for r in $mrules; do
    nmrules=$((nmrules + 1)); mine && [ -z "$apply" ] || continue
    { printf '#define M_VERIFY_OFF M_VR_%s\n' "$r"; cat "$tmp/m_verify.c"; } >"$tmp/t/src/m_verify.c"
    if ! (cd "$tmp/t" && make -s build/tests/mir_test CC="$cc" >"$tmp/log" 2>&1); then
        printf 'mutants: FAIL  the M-IR verifier without rule %s did not build\n' "$r"
        tail -n 20 "$tmp/log"
        fail=1; mmissed=$((mmissed + 1))
        continue
    fi
    if (cd "$tmp/t" && LOWEND_FUZZ_COUNT=0 build/tests/mir_test tests/golden/mir.txt >>"$tmp/log" 2>&1); then
        printf 'mutants: FAIL  the M-IR verifier without rule %s was not caught\n' "$r"; fail=1; mmissed=$((mmissed + 1))
    fi
done
if [ "$nmrules" -lt 12 ]; then
    printf 'mutants: FAIL  found only %s M-IR verifier rules\n' "$nmrules"; fail=1
elif [ "$mmissed" -eq 0 ] && [ -z "$apply" ]; then
    printf 'mutants: ok    each of the %s M-IR verifier rules turned off caught (part %s)\n' "$nmrules" "$part"
fi

# Inline pass mutants.
fresh; sed -i 's#return !fi->self \&\& #return #' "$tmp/t/src/g_pass_inline.c"
grep -qF 'return !g_mod_sym(m, (g_sym){sym})->pabi' "$tmp/t/src/g_pass_inline.c" || { echo 'mutants: FAIL  inline policy mutant did not apply'; fail=1; }
expect_fail "inline copying a function that calls itself" test-core

fresh; sed -i 's#while (break_cycles(\&x, false)) {}#(void)0;#' "$tmp/t/src/g_pass_inline.c"
grep -qF '(void)0;' "$tmp/t/src/g_pass_inline.c" || { echo 'mutants: FAIL  inline cycle mutant did not apply'; fail=1; }
expect_fail "inline not breaking cycles of calls" test-core

fresh; sed -i 's#!fi->self \&\& !g_mod_sym(m, (g_sym){sym})->pabi#(g_mod_sym(m, (g_sym){sym})->kind == G_SK_FUNC) \&\& !fi->self#' "$tmp/t/src/g_pass_inline.c"
grep -qF -e '->kind == G_SK_FUNC) && !fi->self' "$tmp/t/src/g_pass_inline.c" || { echo 'mutants: FAIL  inline pabi mutant did not apply'; fail=1; }
expect_fail "inline copying a byval callee without its own copy" test-core

fresh; sed -i 's#x->fn\[x->cur\].slots > SLOT_BYTES#x->fn[x->cur].slots > UINT64_MAX - 1#' "$tmp/t/src/g_pass_inline.c"
grep -qF 'slots > UINT64_MAX - 1' "$tmp/t/src/g_pass_inline.c" || { echo 'mutants: FAIL  inline tail slots mutant did not apply'; fail=1; }
expect_fail "inline keeping a tail-calling caller's large slots alive" test-core

fresh; sed -i 's#g_b_exit(\&b, depth, vals, nv)#g_b_exit(\&b, depth ? depth - 1 : 0, vals, nv)#' "$tmp/t/src/g_pass_inline.c"
grep -qF 'depth ? depth - 1 : 0, vals' "$tmp/t/src/g_pass_inline.c" || { echo 'mutants: FAIL  inline exit depth mutant did not apply'; fail=1; }
expect_fail "inline leaving one region too few at a return" test-core

fresh; sed -i 's#depth + 1 + f->depth <= G_MAX_DEPTH#depth + 1 + f->depth <= 2 * G_MAX_DEPTH#' "$tmp/t/src/g_pass_inline.c"
grep -qF '<= 2 * G_MAX_DEPTH' "$tmp/t/src/g_pass_inline.c" || { echo 'mutants: FAIL  inline depth limit mutant did not apply'; fail=1; }
expect_fail "inline nesting regions past the limit" test-core

fresh; sed -i 's#: p->settled \&\& unsettled) continue;#: p->settled \&\& unsettled \&\& false) continue;#' "$tmp/t/src/g_pass.c"
grep -qF 'unsettled && false' "$tmp/t/src/g_pass.c" || { echo 'mutants: FAIL  inline settled mutant did not apply'; fail=1; }
expect_fail "g_pass running inline before the other passes settle" test-core

# B7: unused functions left out.
fresh; sed -i 's#ni->op == G_TAILCALL || ni->op == G_SYMADDR) \&\& ni->aux < g->syms.len \&\& dropped#ni->op == G_SYMADDR) \&\& ni->aux < g->syms.len \&\& dropped#' "$tmp/t/src/l_common.c"
grep -qF -e 'ni->op == G_SYMADDR) && ni->aux < g->syms.len && dropped' "$tmp/t/src/l_common.c" || { echo 'mutants: FAIL  unused tailcall mutant did not apply'; fail=1; }
expect_fail "leaving out a function only a tail call reaches" test-core

fresh; sed -i 's#ni->op == G_SYMADDR) \&\& ni->aux < g->syms.len \&\& dropped#ni->op == G_CALLI) \&\& ni->aux < g->syms.len \&\& dropped#' "$tmp/t/src/l_common.c"
grep -qF -e 'ni->op == G_CALLI) && ni->aux < g->syms.len && dropped' "$tmp/t/src/l_common.c" || { echo 'mutants: FAIL  unused symaddr mutant did not apply'; fail=1; }
expect_fail "leaving out a function only its address reaches" test-core

fresh; sed -i 's#seen = exported ? exported\[s\] : si->exported#seen = si->exported || (exported \&\& !ns)#' "$tmp/t/src/l_common.c"
grep -qF -e 'seen = si->exported || (exported && !ns)' "$tmp/t/src/l_common.c" || { echo 'mutants: FAIL  unused entry mutant did not apply'; fail=1; }
expect_fail "leaving out the entry build adds" test-native

fresh; sed -i 's#if (nwork == 0) return G_OK;#if (ns == 0) return G_OK;#' "$tmp/t/src/l_common.c"
grep -qF -e 'if (ns == 0) return G_OK;' "$tmp/t/src/l_common.c" || { echo 'mutants: FAIL  unused no export mutant did not apply'; fail=1; }
expect_fail "leaving everything out of a module that exports nothing" test-core

# B7: loads whose value is already known.
fresh; sed -i 's#return d == 0 || aw == 0 || d < aw || 0 - d < bw;#return d == 0 || aw == 0 || d < aw || (bw == 0 \&\& d);#' "$tmp/t/src/g_pass_mem.c"
grep -qF -e '|| (bw == 0 && d);' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  loads overlap mutant did not apply'; fail=1; }
expect_fail "loads forgetting that a write may start before the place" test-core

fresh; sed -i 's#if (op == G_LOOP) ld_forget_rgn(x, ni->sub_rgn, from, 0);#(void)op;#' "$tmp/t/src/g_pass_mem.c"
grep -qF -e '            (void)op;' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  loads loop mutant did not apply'; fail=1; }
expect_fail "loads carrying a value into a loop that overwrites it" test-core

fresh; sed -i 's#for (uint32_t s = 0; s < ni->nsub; s++) ld_forget_rgn(x, ni->sub_rgn + s, from, 0);#(void)from;#' "$tmp/t/src/g_pass_mem.c"
grep -qF -e '                (void)from;' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  loads arm mutant did not apply'; fail=1; }
expect_fail "loads keeping a value past an arm that overwrites it" test-core

fresh; sed -i 's#k->live = k->at.slot != G_NONE && !sl_at(x->f, k->at.slot)->escaping;#k->live = k->at.slot != G_NONE;#' "$tmp/t/src/g_pass_mem.c"
grep -qF -e 'k->live = k->at.slot != G_NONE;' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  loads call mutant did not apply'; fail=1; }
expect_fail "loads trusting a slot a call may write" test-core

fresh; sed -i 's#return sl_at(x->f, a.slot != G_NONE ? a.slot : b.slot)->escaping;#return x == nullptr;#' "$tmp/t/src/g_pass_mem.c"
grep -qF -e 'return x == nullptr;' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  loads alias mutant did not apply'; fail=1; }
expect_fail "loads trusting an escaped slot against an unknown pointer" test-core

fresh; sed -i 's#h->at.off != k.at.off || h->ty != k.ty) continue;#h->at.off != k.at.off) continue;#' "$tmp/t/src/g_pass_mem.c"
grep -qF -e 'h->at.off != k.at.off) continue;' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  loads type mutant did not apply'; fail=1; }
expect_fail "loads handing over a value of another type" test-core

# B7: memory classes.
fresh; sed -i 's#g_classes_disjoint(x->classes, ni->sub, k->cls)#(x->classes \&\& ni->sub \&\& k->cls \&\& ni->sub != k->cls)#' "$tmp/t/src/g_pass_mem.c"
grep -qF -e 'ni->sub != k->cls)' "$tmp/t/src/g_pass_mem.c" || { echo 'mutants: FAIL  classes pass mutant did not apply'; fail=1; }
expect_fail "loads taking any two classes for disjoint" test-core

fresh; sed -i 's#(writes ? rd\[j\] : 0)#(writes ? 0u : 0u)#' "$tmp/t/src/g_run.c"
grep -qF -e '(writes ? 0u : 0u)' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  classes read-write mutant did not apply'; fail=1; }
expect_fail "g_run letting a write through that a disjoint class has read" test-core

fresh; sed -i 's#memmove(r->marks + at \* w, r->marks + (at + size) \* w, (size_t)tail \* w);#(void)w;#' "$tmp/t/src/g_run.c"
grep -qF -e '            (void)w;' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  classes move mutant did not apply'; fail=1; }
expect_fail "g_run leaving the class marks behind when an object moves" test-core

fresh; sed -i 's#if (size) memset(r->marks + (size_t)r->nbytes \* 2 \* r->clsw, 0, (size_t)size \* 2 \* r->clsw);##' "$tmp/t/src/g_run.c"
grep -qF -e '        r->marks = pm;' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  classes fresh mutant did not apply'; fail=1; }
expect_fail "g_run giving a new object the marks of a dead one" test-core

# B7: checks that cannot fire.
fresh; sed -i 's#if (comes_back(x->m, ni->sub_rgn, 0)) forget_to(x, top);#(void)top; (void)comes_back;#' "$tmp/t/src/g_pass_checks.c"
grep -qF -e '(void)top; (void)comes_back;' "$tmp/t/src/g_pass_checks.c" || { echo 'mutants: FAIL  checks if mutant did not apply'; fail=1; }
expect_fail "checks trusting an if whose then arm comes back" test-core

fresh; sed -i 's#^    forget_to(x, floor);#    (void)floor;#' "$tmp/t/src/g_pass_checks.c"
grep -qF -e '    (void)floor;' "$tmp/t/src/g_pass_checks.c" || { echo 'mutants: FAIL  checks region mutant did not apply'; fail=1; }
expect_fail "checks trusting a check of one arm after the if" test-core

fresh; sed -i 's#comes_back(m, ni->sub_rgn + k, depth + 1)#comes_back(m, ni->sub_rgn + k, depth)#' "$tmp/t/src/g_pass_checks.c"
grep -qF -e 'ni->sub_rgn + k, depth))' "$tmp/t/src/g_pass_checks.c" || { echo 'mutants: FAIL  checks depth mutant did not apply'; fail=1; }
expect_fail "checks counting exits from one level too near" test-core

fresh; sed -i 's#return c != nullptr && c->lo == 0 && c->hi == 0;#return c != nullptr;#' "$tmp/t/src/g_pass_checks.c"
grep -qF -e 'return c != nullptr;' "$tmp/t/src/g_pass_checks.c" || { echo 'mutants: FAIL  checks constant mutant did not apply'; fail=1; }
expect_fail "checks leaving out one that always fires" test-core

fresh; sed -i 's#^\( *\)drop_arm(x, 2 \* ni->sub_rgn + 1 - arm, ni->loc);#\1(void)drop_arm;#' "$tmp/t/src/g_pass_aegraph.c"
grep -qF -e '(void)drop_arm;' "$tmp/t/src/g_pass_aegraph.c" || { echo 'mutants: FAIL  checks record mutant did not apply'; fail=1; }
expect_fail "a check gone with its arm and not on record" test-core

# B7: facts.
fresh; sed -i 's#^    forget_facts(x, facts);#    (void)facts; (void)forget_facts;#' "$tmp/t/src/g_pass_checks.c"
grep -qF -e '(void)forget_facts;' "$tmp/t/src/g_pass_checks.c" || { echo 'mutants: FAIL  facts region mutant did not apply'; fail=1; }
expect_fail "checks trusting a fact of one arm after the if" test-core

fresh; sed -i 's#p.lo ^= turn, p.hi ^= turn, q.lo ^= turn, q.hi ^= turn;#(void)turn;#' "$tmp/t/src/g_pass_checks.c"
grep -qF -e '    (void)turn;' "$tmp/t/src/g_pass_checks.c" || { echo 'mutants: FAIL  facts sign mutant did not apply'; fail=1; }
expect_fail "facts read without the sign in a signed comparison" test-core

fresh; sed -i 's#if (p.lo > p.hi) p.lo = 0, p.hi = all;#(void)all;#' "$tmp/t/src/g_pass_checks.c"
grep -qF -e '    (void)all; /*' "$tmp/t/src/g_pass_checks.c" || { echo 'mutants: FAIL  facts wrap mutant did not apply'; fail=1; }
expect_fail "facts forgetting that a range may go past the end" test-core

fresh; sed -i 's#ICMP_SGE: return p.hi < q.lo;#ICMP_SGE: return p.hi <= q.lo;#' "$tmp/t/src/g_pass_checks.c"
grep -qF -e 'ICMP_SGE: return p.hi <= q.lo;' "$tmp/t/src/g_pass_checks.c" || { echo 'mutants: FAIL  facts bound mutant did not apply'; fail=1; }
expect_fail "facts taking an equal bound for a smaller one" test-core

fresh; sed -i 's#> (((u128)f->hi - f->lo) \& all)) return stop(x, G_RUN_FACT, n);#> (((u128)f->hi - f->lo) \& all)) return true;#' "$tmp/t/src/g_run.c"
grep -qF -e '- f->lo) & all)) return true;' "$tmp/t/src/g_run.c" || { echo 'mutants: FAIL  facts run mutant did not apply'; fail=1; }
expect_fail "g_run going past a false fact" test-core

# B7: division by a constant.
fresh; sed -i 's#if (d - r <= UINT64_C(1) << k) return#if (d - r <= UINT64_C(2) << k) return#' "$tmp/t/src/g_pass_div.c"
grep -qF -e 'UINT64_C(2) << k) return' "$tmp/t/src/g_pass_div.c" || { echo 'mutants: FAIL  divc bound mutant did not apply'; fail=1; }
expect_fail "divc taking a multiplier not close enough" test-core

fresh; sed -i 's#g_val neg = shift(x, G_SHR_U, a, w - 1);#g_val neg = kval(x, 0, 0);#' "$tmp/t/src/g_pass_div.c"
grep -qF -e 'g_val neg = kval(x, 0, 0);' "$tmp/t/src/g_pass_div.c" || { echo 'mutants: FAIL  divc sign mutant did not apply'; fail=1; }
expect_fail "divc rounding a negative quotient down" test-core

fresh; sed -i 's#if (lo == ones \&\& (w <= 64 || hi == ~UINT64_C(0))) return G_OK;#(void)ones;#' "$tmp/t/src/g_pass_div.c"
grep -qF -e '(void)ones; /* -1' "$tmp/t/src/g_pass_div.c" || { echo 'mutants: FAIL  divc trap mutant did not apply'; fail=1; }
expect_fail "divc losing the trap of MIN / -1" test-core

fresh; sed -i 's#\*minus1 = (c->lo & ones) == ones \&\& (w <= 64 || hi == ~0ull);#*minus1 = false;#' "$tmp/t/src/l_x64.c"
grep -qF -e '*minus1 = false;' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  division check mutant did not apply'; fail=1; }
expect_fail "the lowering leaving out the check of MIN / -1" test-core

# The validator's relations between loops: each part of the induction left out in turn.
fresh; sed -i 's#dropped |= settle(assumed, bl.act, heads\[k\].*#pass#' "$tmp/t/tests/gir_tv.py"
grep -q 'if what == "enter":$' "$tmp/t/tests/gir_tv.py" && ! grep -q 'settle(assumed, bl.act' "$tmp/t/tests/gir_tv.py" || { echo 'mutants: FAIL  relation entry mutant did not apply'; fail=1; }
expect_fail "the validator not asking a loop relation at the entry" test-core

fresh; sed -i 's#dropped |= settle(assumed, z3.And(on, bl.after.nexted), .*#pass#' "$tmp/t/tests/gir_tv.py"
! grep -q 'settle(assumed, z3.And(on, bl.after.nexted)' "$tmp/t/tests/gir_tv.py" || { echo 'mutants: FAIL  relation step mutant did not apply'; fail=1; }
expect_fail "the validator not asking a loop relation after a round" test-core

fresh; sed -i '/^    mod.trace.append(("event", len(mod.events)))$/d' "$tmp/t/tests/gir_tv.py"
! grep -q 'mod.trace.append(("event"' "$tmp/t/tests/gir_tv.py" || { echo 'mutants: FAIL  relation event mutant did not apply'; fail=1; }
expect_fail "the validator not comparing events where loops are related" test-core

# Lanes: each mutant is right for numbers of one lane and wrong for some lanes.
exact_mutant "a product of 64-bit lanes with one cross product twice" src/l_x64.c 'uint32_t p2 = V(PMULUDQ, a, bh);' 'uint32_t p2 = V(PMULUDQ, ah, b); (void)bh;' test-core
exact_mutant "lanes compared unsigned as if signed" src/l_x64.c '        a = V(PXOR, a, k);' '        (void)k;' test-core
exact_mutant "64-bit lanes compared by their high halves alone" src/l_x64.c 'uint32_t r = V(POR, ed, g);' 'uint32_t r = g; (void)ed;' test-core
exact_mutant "an unordered comparison of lanes that says no to a NaN" src/l_x64.c '[G_FCMP_ULT] = {NLE, true}' '[G_FCMP_ULT] = {LT, false}' test-core
exact_mutant "scan: what a jump passes taken for the parameter before the block" src/m_scan.c 'if (to != M_NONE && !param_at(x, to) &&' 'if (to != M_NONE && (!param_at(x, to) || true) &&' test-isel
exact_mutant "scan: a register still has its value after a call" src/m_scan.c 'if (clob >> r & 1) x->holds[r] = M_NONE;' '(void)clob;' test-isel
exact_mutant "scan: a register still has its value after another is made in it" src/m_scan.c 'o->reg < 64) x->holds[o->reg] = v;' 'o->reg < 64 && v != M_NONE) x->holds[o->reg] = v;' test-isel
exact_mutant "scan: a value read where the instruction first puts another" src/m_scan.c 'keep(x, &p, avoid | fixed);' 'keep(x, &p, 0);' test-isel
exact_mutant "scan: a value overwritten where it was read a moment before" src/m_scan.c 'over |= 1ull << loads[j].dst.index;' 'over |= 0;' test-isel
exact_mutant "scan: registers as one of two ways into a block leaves them" src/m_scan.c 'pred[o->reg] = pred[o->reg] == MANY ? b : M_NONE;' 'pred[o->reg] = b;' test-isel
exact_mutant "scan: a value read later not put away" src/m_scan.c 'read[m_func_mem(g, o->reg)->slot] = true;' 'read[m_func_mem(g, o->reg)->slot] = b == 0;' test-isel
exact_mutant "scan: a parameter nobody reads not passed" src/m_scan.c 'read[s] = x->param[s];' 'read[s] = false;' test-x64
exact_mutant "scan: every value read back from the stack" src/m_scan.c 'if (x->holds[r] == v && !(avoid' 'if (x->holds[r] == v && v == M_NONE && !(avoid' test-core-tools
exact_mutant "scan: what nobody reads put away" src/m_scan.c 'if (out && puts && !read[' 'if (out && puts && false && !read[' test-core-tools
exact_mutant "scan: a register taken that is wanted next" src/m_scan.c 'if (n > far) best = r, far = n;' 'if (n > far && best == 64) best = r, far = n;' test-core-tools
exact_mutant "half of a lane value read back from its spill slot" src/m_scan.c 'pre[k].dst, pre[k].src, pre[k].wide ? 16 : 8)' 'pre[k].dst, pre[k].src, 8)' test-core
exact_mutant "half of a lane value kept while a cycle of moves is broken" src/m_moves.c 'one(m, f, b, pk, c.dst, wide, scratch)' 'one(m, f, b, pk, c.dst, false, scratch)' test-core
exact_mutant "an allocation checker that takes half a lane value for the whole" src/m_check.c 'width < 16 && w < c->vwords' 'false && width && w < c->vwords' test-core
exact_mutant "a validator that adds lanes as one number" tests/gir_tv.py 'if op not in ("add", "sub",' 'if op not in ("sub",' test-core

exact_mutant "a trap that jumps to the cold block of another function" src/l_common.c 'if (r->func == x->f->sym) cold' 'if (r->func != G_NONE) cold' test-x64
exact_mutant "a trap record made again for every check" src/l_common.c '    R->at[i] = R->all.len;' '' test-x64
exact_mutant "a float comparison read from the flags with its operands not turned round" src/l_x64.c 'swap ? b : a, swap ? a : b, *fl' 'a, b, *fl' test-isel
exact_mutant "an equality of floats read from one flag, true for a NaN" src/l_x64.c 'd->sub != G_FCMP_OEQ && d->sub' 'd->sub' test-isel

# The public library.
exact_mutant "running out of memory told as an error of the text" src/g_parse.c 'if (p.scratch.refused || m->arena.refused) e' 'if (false) e' test-api
exact_mutant "an option of a later version ignored" src/api.c 'k < given->size && !why' 'false && k < given->size' test-api
exact_mutant "a level that is not one accepted" src/api.c 'if (o->level != 0 && o->level != 1) why' 'if (false) why' test-api
exact_mutant "a result left as it was found when an argument is bad" src/api.c '    *r = (lowend_result){0};
    g_arena a;' '    if (gir) *r = (lowend_result){0};
    g_arena a;' test-api
exact_mutant "a string of the result never released" src/api.c '    free(result->messages);' '' test-api
exact_mutant "a copy that failed taken for an empty one" src/api.c 'if (!p) return false;' 'if (!p) return true;' test-api
exact_mutant "the internal names left global in the library" Makefile "--wildcard --keep-global-symbol='lowend_*'" '' test-api
exact_mutant "the library able to start a process" Makefile '$(filter-out %/o_host.o %/o_tool.o %/o_import.o %/g_entry.o,$(LIB_OBJ))' '$(LIB_OBJ)' test-api

# B8: the aarch64 table and its text.
exact_mutant "aarch64: a symbol named as a register, not quoted" src/t_a64.c 'if (!reg_name(name, len)) {' 'if (!reg_name(name, 0)) {' test-a64
exact_mutant "aarch64: a logical immediate of two runs taken" src/t_a64.c 'return (starts & (starts - 1)) == 0;' 'return (starts & (starts - 1)) == 0 || e == 64;' test-a64
exact_mutant "aarch64: movn without turning its bits" src/t_a64.c 'imm(w, first && neg ? 0xffff ^ p : p);' 'imm(w, p);' test-a64
exact_mutant "aarch64: an address past what the instruction holds" src/t_a64.c 'd % size == 0 && d / size < 4096)' 'd / size < 4096)' test-a64
exact_mutant "aarch64: two condition codes in each other's place" src/t_a64.c '"ge", "lt", "gt", "le"}' '"lt", "ge", "gt", "le"}' test-a64
exact_mutant "aarch64: the wrong source width in a conversion" src/t_a64_ops.inc 'A_OP(SCVTF_S,  "scvtf",   AX_FGPR,   4,' 'A_OP(SCVTF_S,  "scvtf",   AX_FGPR,   8,' test-a64

# The aarch64 lowering and frame, run under qemu.
exact_mutant "aarch64: the borrow read as x86-64 has it" src/l_a64.c 'sg ? A_CC_VS : sub ? A_CC_LO : A_CC_HS' 'sg ? A_CC_VS : A_CC_HS' test-a64
exact_mutant "aarch64: a division by 0 that gives 0" src/l_a64.c '        if (!kn || k == 0) l_trap_when(x, A_CC_EQ, cmp_k(x, w, b, 0), G_NONE, n);
' '' test-a64
exact_mutant "aarch64: MIN / -1 that gives MIN" src/l_a64.c '        if (sg && (!kn || k == m1)) { /* (a ^ MIN)' '        if ((void)m1, false) { /* (a ^ MIN)' test-a64
exact_mutant "aarch64: a remainder with its factors and dividend mixed up" src/l_a64.c 'U(q), U(b), U(a));' 'U(a), U(b), U(q));' test-a64
exact_mutant "aarch64: a rotate of a byte that repeats it only twice" src/l_a64.c 's < 32; s *= 2' 's < 16; s *= 2' test-a64
exact_mutant "aarch64: a narrow shift by the whole count" src/l_a64.c 'two_k(x, T_A64_AND, 4, c, 8 * nb - 1, 4)' 'two_k(x, T_A64_AND, 4, c, 31, 4)' test-a64
exact_mutant "aarch64: a signed product whose high half is held against zeros" src/l_a64.c 'two_k(x, T_A64_ASR, 8, *v, 63, 8)' 'two_k(x, T_A64_LSR, 8, *v, 63, 8)' test-a64
exact_mutant "aarch64: a signed comparison of narrow values as they lie" src/l_a64.c '    if (sg) {
        a = sx(x, a, t, opw(t));' '    if (false) {
        a = sx(x, a, t, opw(t));' test-a64
exact_mutant "aarch64: a case constant that cmp does not hold" src/l_a64.c 't_a64_arith_imm(k) ? m_imm' 'true ? m_imm' test-a64
exact_mutant "aarch64: a tail call that grows the stack" src/l_a64.c 'if (s.np > room)' 'if (false)' test-core
exact_mutant "aarch64: fcmp.one that forgets greater" src/l_a64.c 'case G_FCMP_ONE: *cc2 = A_CC_GT; return' 'case G_FCMP_ONE: return' test-a64
exact_mutant "aarch64: fcmp.ult false for a NaN" src/l_a64.c 'case G_FCMP_ULT: return A_CC_LT;' 'case G_FCMP_ULT: return A_CC_LO;' test-a64
exact_mutant "aarch64: a float a fraction below MIN taken for out of range" src/l_a64.c 'bool gt = !sg || N <= (w == 4 ? 24u : 53u);' 'bool gt = !sg;' test-a64
exact_mutant "aarch64: a float above the range converted" src/l_a64.c '    l_trap_when(x, A_CC_PL, fflags(x, w, a, hi), G_NONE, n);
' '    (void)hi;
' test-a64
exact_mutant "aarch64: a narrow signed integer to a float as it lies" src/l_a64.c 'src = sg ? sx(x, a, it, opw(it)) : a' 'src = a' test-a64
exact_mutant "aarch64: an i128 shifted by 0 with the other half brought in" src/l_a64.c 'l = two_k(x, T_A64_LSR, 8, lo, 1, 8);' 'l = lo;' test-a64
exact_mutant "aarch64: shr.s of an i128 by 64 or more filled with zeros" src/l_a64.c 'fill = sg ? two_k(x, T_A64_ASR, 8, *hi, 63, 8) : kreg(x, 8, 0);' 'fill = kreg(x, 8, 0);' test-a64
exact_mutant "aarch64: an i128 subtraction without its borrow" src/l_a64.c 'carry_op(x, T_A64_SBCS, *hi, bh, f1, &f2)' 'flag_op(x, T_A64_SUBS, *hi, bh, &f2)' test-a64
exact_mutant "aarch64: subo.u of i128 with the borrow read as a carry" src/l_a64.c 'A_CC_VS : sub ? A_CC_LO : A_CC_HS, f2' 'A_CC_VS : A_CC_HS, f2' test-a64
exact_mutant "aarch64: an i128 comparison that does not swap" src/l_a64.c 'bool swap = p == G_ICMP_SLE || p == G_ICMP_SGT ||' 'bool swap = p == G_ICMP_SLE ||' test-a64
exact_mutant "aarch64: a 256-bit product without its last carry" src/l_a64.c 'w[3] = carry_op(x, T_A64_ADCS, a3, z, f, &f);' 'w[3] = a3;' test-a64
exact_mutant "aarch64: an i128 quotient without its high half" src/l_a64.c 'q1 = pick8(x, A_CC_EQ, fl, qh, z);' 'q1 = pick8(x, A_CC_EQ, fl, z, z);' test-a64
exact_mutant "aarch64: an i128 to a float with the lost bits forgotten" src/l_a64.c 'U(two(x, T_A64_ORR, 8, v, low, 8))' 'U(v)' test-a64
exact_mutant "aarch64: 2^63 to an i128 by the 64-bit conversion" src/l_a64.c 'cmp_k(x, 8, e, bias + 63)' 'cmp_k(x, 8, e, bias + 64)' test-a64
exact_mutant "aarch64: an i128 case by its low half" src/l_a64.c 'U(two(x, T_A64_ORR, 8, l, h, 8)), m_imm(0)' 'U(two(x, T_A64_ORR, 8, l, ((void)h, l), 8)), m_imm(0)' test-a64
exact_mutant "a call of 33 operands not allocated" src/m_scan.c '#define MAX_OPS 40' '#define MAX_OPS 32' test-a64
exact_mutant "aarch64: lanes compared the other way round" src/l_a64.c '[G_ICMP_SLT] = {1, true, false}' '[G_ICMP_SLT] = {1, false, false}' test-a64
exact_mutant "aarch64: unsigned lanes compared as signed ones" src/l_a64.c '[G_ICMP_UGE] = {4, false, false}' '[G_ICMP_UGE] = {2, false, false}' test-a64
exact_mutant "aarch64: vfcmp.uge false for a NaN" src/l_a64.c 'case G_FCMP_UGE: return vcmp(x, gt, a, b, true, true);' 'case G_FCMP_UGE: return vcmp(x, ge, a, b, false, false);' test-a64
exact_mutant "aarch64: vfcmp.ord that forgets equal lanes" src/l_a64.c 'p == G_FCMP_ONE || p == G_FCMP_UEQ ? gt : ge' 'true ? gt : ge' test-a64
exact_mutant "aarch64: a product of 64-bit lanes with lane 0 twice" src/l_a64.c 'a1 = lane_int(x, a, 8, 1), b1' 'a1 = lane_int(x, a, 8, 0), b1' test-a64
exact_mutant "aarch64: a select of lanes by one bit of the condition" src/l_a64.c 'U(sx(x, arg(x, ni, 0, n), G_TY_I1, 8))' 'U(arg(x, ni, 0, n))' test-a64
exact_mutant "aarch64: lanes on the stack in one place" src/l_a64.c '(g_ty_is_lane(t) ? 2 : 1);
    if (end' '((void)t, 1);
    if (end' test-a64
exact_mutant "aarch64: lanes counted as one place of the stack" src/l_a64.c 'is_wide(t) || g_ty_is_lane(t) ? 2 : 1' 'is_wide(t) ? 2 : 1' test-a64
exact_mutant "aarch64: an atomic loop that leaves when its store failed" src/t_a64.c '"cbnz", 8)' '"cbz", 8)' test-a64
exact_mutant "aarch64: a store without its reservation" src/t_a64.c 'ord->imm & 2 ? "stlxr" : "stxr", wd), put_reg(w, A_X17, 4), comma(w);' 'ord->imm & 2 ? "stlr" : "str", wd);' test-a64
exact_mutant "aarch64: a seq_cst read-modify-write that does not acquire" src/l_a64.c '(acq ? 1 : 0)' '(acq && o != G_ORDER_SEQ_CST ? 1 : 0)' test-a64
exact_mutant "aarch64: a release store as a plain one" src/l_a64.c 'if (rel) E(x, STLR' 'if (rel && o != G_ORDER_RELEASE) E(x, STLR' test-a64
exact_mutant "aarch64: an acquire load as a plain one" src/l_a64.c 'if (acq) E(x, LDAR' 'if (acq && o != G_ORDER_ACQUIRE) E(x, LDAR' test-a64
exact_mutant "aarch64: a release fence that holds loads alone" src/l_a64.c 'rel ? T_A64_DMB : T_A64_DMBLD' 'o == G_ORDER_SEQ_CST ? T_A64_DMB : T_A64_DMBLD' test-a64
exact_mutant "aarch64: an atomic whose old value may take the address's register" src/l_a64.c 'd.when = M_EARLY;' '(void)0;' test-a64
exact_mutant "aarch64: a compare-and-swap that always says it swapped" src/l_a64.c 'flag_bit(x, A_CC_EQ, fl));
        return !failed(x);
    }
    static' 'flag_bit(x, A_CC_LS, fl));
        return !failed(x);
    }
    static' test-a64
exact_mutant "aarch64: the bits of bsl taken the other way" src/t_a64_ops.inc 'A_OP(BSL,       "bsl"' 'A_OP(BSL,       "bif"' test-a64
exact_mutant "aarch64 with C: an __int128 from an odd register on" src/l_a64.c 'even = wide || (parts' 'even = (parts' test-a64-c
exact_mutant "aarch64 with C: two floats looked for in integer registers" src/l_a64.c 'bool fl = in_xmm(t0) && t0 == t1;' 'bool fl = t0 == G_TY_F64 && t0 == t1;' test-a64-c
exact_mutant "aarch64 with C: a struct of 16 bytes passed by its address" src/l_a64.c '.mem = st->size > 16, .even' '.mem = st->size > 15, .even' test-a64-c
exact_mutant "aarch64 with C: a struct of floats passed as integers" src/l_a64.c 'if (same && st->size % elt == 0' 'if (false && st->size % elt == 0' test-a64-c
exact_mutant "aarch64 with C: a struct with a hole taken for floats alone" src/l_a64.c 'covered == (1u << n) - 1' 'covered != 0' test-a64-c
exact_mutant "aarch64 with C: an odd register for a struct aligned to 16" src/l_a64.c 'if (even && !fl) *next' 'if (false) *next' test-a64-c
exact_mutant "aarch64 with C: a struct aligned to 16 at any stack place" src/l_a64.c 'if (even) p->stk' 'if (false) p->stk' test-a64-c
exact_mutant "aarch64 with C: registers left used after an argument went to the stack" src/l_a64.c '    *next = NARG;
' '' test-a64-c
exact_mutant "aarch64 with C: a large struct passed without a copy" src/l_a64.c '            copy_to_slot(x, sl, 0, r, a->cs.size);
            r = slot_at(x, sl);
        } else if (!in_xmm(a->t) && bytes_of(a->t) < 4)' '            copy_to_slot(x, sl, 0, r, a->cs.size);
        } else if (!in_xmm(a->t) && bytes_of(a->t) < 4)' test-a64-c
exact_mutant "aarch64 with C: the address of a large result in x0" src/l_a64.c 'm_fixed(U(back_to), A_X8)' 'm_fixed(U(back_to), A_X0)' test-a64-c
exact_mutant "aarch64 with C: a struct read past its end" src/l_a64.c 'return left < c->elt ? (unsigned)left : c->elt;' '(void)left; return c->elt;' test-a64-c
exact_mutant "aarch64 with C: a signed narrow argument zero-extended" src/l_a64.c 'a->ext == G_EXT_SIGN ? sx' 'false ? sx' test-a64-c
exact_mutant "aarch64 with C: bits above a narrow value from C trusted" src/l_a64.c 'if (bytes_of(ty_of(x, v)) < 8) widen(x, r, raw, ty_of(x, v));
    else ' '' test-a64-c
exact_mutant "aarch64 with C: a struct aligned to 32 used where gcc put it" src/l_a64.c 'if (a->cs.align > 16) { /*' 'if (false) { /*' test-a64-c
exact_mutant "aarch64: ldp whose second load needs what the first overwrote" src/t_a64.c '(x.reg == y.reg || x.reg == x.base)' 'x.reg == y.reg' test-a64
exact_mutant "aarch64: ldp and stp with their registers in the order of the text" src/t_a64.c 'put_access_reg(w, lo), comma(w), put_access_reg(w, hi);' 'put_access_reg(w, hi), comma(w), put_access_reg(w, lo);' test-a64
exact_mutant "aarch64: tbz on the bit beside the sign" src/t_a64.c '        bit = bits - 1;' '        bit = bits - 2;' test-a64
exact_mutant "aarch64: cbz for a branch on what is not 0" src/t_a64.c '? "cbnz" : "cbz"' '? "cbz" : "cbnz"' test-a64
exact_mutant "aarch64: tbz further than it reaches" src/l_asm.c 'NEAR = 1600' 'NEAR = 160000' test-a64
exact_mutant "aarch64: a field one bit too wide" src/l_a64.c 'm_imm(lo), m_imm(many)}' 'm_imm(lo), m_imm(many + 1)}' test-a64
exact_mutant "aarch64: any mask taken for a field" src/l_a64.c ' || (mask & (mask + 1)) != 0 ||' ' ||' test-a64
exact_mutant "aarch64: no frame for a function that calls" src/l_a64_frame.c 'x.none = x.still && !late.any && !calls(f2);' 'x.none = x.still && !late.any && (calls(f2) || true);' test-isel
exact_mutant "aarch64: without a frame, the incoming area looked for above one" src/l_a64_frame.c 'x.base[k] = A_SP, x.off[k] = 0;' 'x.base[k] = A_SP;' test-a64
exact_mutant "aarch64: saved registers noted in each other's place" src/l_a64_frame.c 'x->saved[j], save_at(j) - 16)' 'x->saved[j], save_at(j ^ 1) - 16)' test-a64
exact_mutant "aarch64: a slot place the instruction does not hold" src/l_a64_frame.c 'if (size ? !t_a64_reach(d, size) :' 'if (size ? d == INT64_MIN :' test-a64
exact_mutant "aarch64: a slot place held to the rule of add" src/l_a64_frame.c 'if (size ? !t_a64_reach(d, size) :' 'if (size == 99 ? true :' test-a64
exact_mutant "aarch64: slots aligned past 16 with sp left as it was" src/l_a64_frame.c 'm_imm(-(int64_t)x->amax)' 'm_imm(-16)' test-a64
exact_mutant "aarch64: callee-saved registers not given back" src/l_a64_frame.c '    for (unsigned k = 0; k < x->nsaved; k++) E(x, b, MOV, 8, D(x->saved[k]), mem(x, A_X29, save_at(k)));
' '' test-a64
exact_mutant "aarch64: a frame note 16 bytes off" src/l_a64_frame.c 'cfi(x, b, M_CFI_OFFSET, x->saved[j], save_at(j) - 16);' 'cfi(x, b, M_CFI_OFFSET, x->saved[j], save_at(j));' test-a64
exact_mutant "aarch64: a large frame that steps over the guard page" src/l_a64_frame.c 'x.probe = total > PROBE_OVER || x.amax != 0;' 'x.probe = false;' test-a64
exact_mutant "aarch64: incoming arguments looked for at the saved registers" src/l_a64_frame.c 'M_SLOT_ARGS_IN ? 16 : 0' 'M_SLOT_ARGS_IN ? 0 : 0' test-a64
exact_mutant "aarch64 selection: a constant added that should be subtracted" src/l_a64.c 'sub == same ? T_A64_SUB : T_A64_ADD' 'sub ? T_A64_SUB : T_A64_ADD' test-a64
exact_mutant "aarch64 selection: a constant on the left of a comparison left as if on the right" src/l_a64.c '        p = swapped[p];
' '        (void)swapped;
' test-a64
exact_mutant "aarch64 selection: a narrow constant of a signed comparison zero-extended" src/l_a64.c 'if (sg && bits < 32 && k >>' 'if (sg && bits < 1 && k >>' test-a64
exact_mutant "aarch64 selection: cmn with the constant negated at the wrong width" src/l_a64.c 'uint64_t m = minus(k, w == 8 ? G_TY_I64 : G_TY_I32);
    if (t_a64_arith_imm(k)) return cmp_k(x, w, a, k);' 'uint64_t m = minus(k, G_TY_I64);
    if (t_a64_arith_imm(k)) return cmp_k(x, w, a, k);' test-a64
exact_mutant "aarch64 selection: a product added where it is subtracted" src/l_a64.c 'sub ? T_A64_MSUB : T_A64_MADD' '!sub ? T_A64_MSUB : T_A64_MADD' test-a64
exact_mutant "aarch64 selection: a shifted value added unshifted" src/l_a64.c 'm_imm((int64_t)(c & (bits_of(t) - 1)))}, 4);
    }
    return narrow' 'm_imm((int64_t)(c & 1))}, 4);
    }
    return narrow' test-a64
exact_mutant "aarch64 selection: bits above a narrow type left by a product added" src/l_a64.c '    return narrow(x, r, t);
}

/* A node of integers up to 64' '    return r;
}

/* A node of integers up to 64' test-a64
exact_mutant "aarch64 selection: a rotate right by the count of a rotate left" src/l_a64.c 'T_A64_ROR, w, a, bits - k, nb)' 'T_A64_ROR, w, a, k, nb)' test-a64
exact_mutant "aarch64 selection: a narrow signed shift by a constant without its sign" src/l_a64.c 'T_A64_ASR, w, sx(x, a, t, w), k, nb)' 'T_A64_ASR, w, a, k, nb)' test-a64
exact_mutant "aarch64 selection: an index scaled though the machine cannot" src/l_a64.c '(p.sh && 1u << p.sh != size) ||' '(p.sh && size == 99) ||' test-a64
exact_mutant "aarch64 selection: the displacement beside an index forgotten" src/l_a64.c 'if (p.disp || (p.sh' 'if ((p.sh' test-a64
exact_mutant "aarch64 selection: a displacement added before a shift not shifted" src/l_a64.c 'r.disp += c * (1 << r.sh);' 'r.disp += c;' test-a64
exact_mutant "aarch64 selection: a displacement the load does not reach" src/l_a64.c 'if (!t_a64_reach(p.disp, size)) b' 'if (size == 99) b' test-a64
exact_mutant "aarch64 selection: the ptradd under an address forgotten" src/l_a64.c '        r.disp += (int64_t)k;
        r.base' '        r.base' test-a64
exact_mutant "aarch64 selection: a mask tested as its lowest bit" src/l_a64.c 'E(x, TST, opw(t), 0, U(r), m_imm((int64_t)k), m_flags_def(*fl));' 'E(x, TST, opw(t), 0, U(r), m_imm(1), m_flags_def(*fl));' test-a64
exact_mutant "aarch64 selection: an overflow read from the flags the other way" src/l_a64.c 'x->of_cc = cc;' 'x->of_cc = cc ^ 1;' test-a64
exact_mutant "aarch64 selection: a lazy value made once and used in another block" src/l_a64.c 'kind == LZ_CONST && x->kb[v] == x->b)' 'kind == LZ_CONST && x->kb[v] != 0)' test-a64
exact_mutant "aarch64 selection: a slot not cleared" src/l_a64.c 'bool blank = !l_slot_overwritten(x->g, n, size);' 'bool blank = l_slot_overwritten(x->g, n, size);' test-a64
exact_mutant "aarch64 selection: a fcmp of two codes read from one" src/l_a64.c 'd->sub != G_FCMP_ONE && d->sub != G_FCMP_UEQ ? LZ_CMP' 'd->sub != G_FCMP_ONE ? LZ_CMP' test-a64
exact_mutant "aarch64 selection: MIN / -1 not looked for when the divisor is -1" src/l_a64.c '(!kn || k == m1)' '(!kn || (k == m1 && bits == 1))' test-a64
exact_mutant "aarch64 selection: addresses never taken into loads" src/l_a64.c 'if (d->op != G_PTRADD || !same) return LZ_NO;' 'if (d->op != G_PTRADD || same) return LZ_NO;' test-a64
exact_mutant "aarch64 selection: a comparison never left in the flags" src/l_a64.c '? LZ_CMP : LZ_NO; /* a cmp at each use' '? LZ_NO : LZ_NO; /* a cmp at each use' test-a64
exact_mutant "passes: a walk of a value for each way to it" src/g_pass_aegraph.c 'if (n->mark_rgn == target_rgn && n->mark_slot <= slot) return;' 'if (n->mark_rgn == target_rgn && n->mark_slot < slot) return;' test-core
exact_mutant "build: a program without a start said to be built" src/o_tool.c 'if (strstr(r->out, "cannot find entry symbol")) {' 'if (strstr(r->out, "cannot find entry symbol!")) {' test-core
exact_mutant "build: lowend's runtime linked before the objects given" src/lowend_main.c 'objs[1 + k] = argv[k];
    objs[nobj - 1] = lib;' 'objs[2 + k] = argv[k];
    objs[1] = lib;' test-core
exact_mutant "build: a program on musl that asks for its library by this machine's path" src/o_tool.c 'if (musl && beside) {' 'if (musl && !beside) {' test-core
exact_mutant "build: a trap routine of the wrong type taken" src/l_asm.c 'if (si->kind != G_SK_FUNC || !si->exported) return false;' 'return si->kind == G_SK_FUNC;' test-core
exact_mutant "runtime: a trap that forgets what stdio holds" src/rt/trap.gir '  %f: i32, $a = call @fflush(%zero, $s)
' '  %f: i32, $a = load %record, $s align=4
' test-core
exact_mutant "runtime: results printed before what stdio holds" src/rt/main.gir '  %f: i32, $f = call @fflush(%zero, $s)
  $end = loop (%q: ptr = %p, %left: i64 = %n, $a = $f)' '  $end = loop (%q: ptr = %p, %left: i64 = %n, $a = $s)' test-core
exact_mutant "runtime: a decimal past 2^128 taken" src/rt/main.gir '%over: i1 = or %big, %round' '%over: i1 = and %big, %round' test-core
exact_mutant "runtime: a float argument with more bits than fit taken" src/rt/main.gir '%can: i1 = and %fits, %low' '%can: i1 = or %fits, %low' test-core
exact_mutant "runtime: zeros in front of an integer taken" src/rt/main.gir '%g0: i1 = or %lead, %short' '%g0: i1 = or %lead, %yes' test-core
exact_mutant "entry: a token handed back by every function's returns" src/g_entry.c 'if (r != si->body) continue;' 'if (r == G_NONE) continue;' test-core
exact_mutant "entry: the parameters of a function given a token read where they were" src/g_entry.c 'if (*v >= was && *v - was < np)' 'if (*v >= was && *v - was + 1 < np)' test-core
exact_mutant "debug: a function said to end where it begins" src/l_asm.c 'put_edge(w, "e", s);
        g_put(w->o, "-");' 'put_edge(w, "b", s);
        g_put(w->o, "-");' test-core
exact_mutant "debug: a function without a line at its entry" src/l_asm.c 'if ((placed = li != nullptr)) put_loc(w, w->fileno[li->file], li->line);' 'placed = li != nullptr;' test-core
exact_mutant "debug: a local function said to be global" src/l_asm.c '!w->exported || w->exported[s] ? "\t.byte 3' '!w->exported || !w->exported[s] || true ? "\t.byte 3' test-core
exact_mutant "debug: the unit named after the second file" src/l_asm.c 'if (w->fileno[k] == 1) put_string' 'if (w->fileno[k] == w->nfiles) put_string' test-core
exact_mutant "an assembler for another machine taken" src/o_tool.c 'strlen(mc->gnu_target)) != 0 || mc->mingw' 'strlen(mc->gnu_target)) > 1000 || mc->mingw' test-core
exact_mutant "the options of an older caller refused" src/api.c 'given->size != offsetof(lowend_options, target) &&' 'true &&' test-api
exact_mutant "a target lowend does not know taken for the default" src/api.c '? l_a64_backend() : nullptr;' '? l_a64_backend() : l_x64_backend();' test-api
exact_mutant "merge: a value made inside the region asked for outside it" src/g_pass_merge.c 'if (!within(m, node(m, owner(m, v))->rgn, home(m, one[v]))) continue;' '(void)within; (void)owner; (void)home;' test-core
exact_mutant "merge: two values given taken for the last of them" src/g_pass_merge.c '*w = *w == G_NONE ? v : (uint32_t)MANY;' '*w = v;' test-core
exact_mutant "merge: a parameter gone with another one's operand" src/g_pass_mem.c 'if (to == G_NONE || gone[to + k] == G_NONE) av[na++]' 'if (to == G_NONE || k >= na + 1 || gone[to + k] == G_NONE) av[na++]' test-core
exact_mutant "merge: a parameter another one asks for left out" src/g_pass_merge.c '(gone[to + k] != G_NONE || !asked[to + k])' '(gone[to + k] != G_NONE || !asked[to + k] || v != to + k)' test-core
exact_mutant "aegraph: a result taken for what one of its exits gives" src/g_pass_aegraph.c '*one = *one == G_NONE || *one == ab[k] ? ab[k] : GIVEN_MANY;' '*one = ab[k];' test-core
exact_mutant "aegraph: a result taken for a value made inside its region" src/g_pass_aegraph.c 'one < GIVEN_MANY && rgn_is_ancestor(x, en_at(x, one)->min_rgn, sk_id);' 'one < GIVEN_MANY;' test-core
exact_mutant "aegraph: the step of a loop written before what still asks for the old value" src/g_pass_aegraph.c '(last == 1)) mark_slot_needs' '(last == 0)) mark_slot_needs' test-core
exact_mutant "aegraph: a value written after what asks for it" src/g_pass_aegraph.c 'if (en_at(x, id)->first_slot != i) break;' 'if (en_at(x, id)->first_slot > i + 1) break;' test-core
exact_mutant "a place written without the function it comes from" src/g_print.c 'if (!(fn.len == p->fn->len &&' 'if (false && !(fn.len == p->fn->len &&' test-core
exact_mutant "places: the last one holds into the next function" src/g_parse.c '        p->held = G_NONE;
        (void)parse_body' '        if (!p->held_file) p->held = G_NONE;
        (void)parse_body' test-core-units
exact_mutant "places: a place at the end of a line holds for the next" src/g_parse.c 'if (loc != G_NONE) file->used = true;' 'if (loc != G_NONE) { file->used = true; p->held = loc; p->held_file = file; }' test-core-units
exact_mutant "places: a file that no statement stands in taken as used" src/g_parse.c 'if (!place_of(p, &at, &p->held, &p->held_file)) p->held = G_NONE;' 'if (!place_of(p, &at, &p->held, &p->held_file)) p->held = G_NONE; else if (p->held_file) p->held_file->used = true;' test-core-units
exact_mutant "places: no line where they end" src/g_print.c 'if (loc == G_NONE) { g_put(p->s, "!-\n"); return; }' 'if (loc == G_NONE) return;' test-core-units
exact_mutant "places: the function not looked at for a new line" src/g_print.c '&& x->line == y->line && f.len == g.len && memcmp(f.s, g.s, f.len) == 0' '&& x->line == y->line && (f.len || g.len)' test-core-units
exact_mutant "skip: an answer given as 0 or -1 taken for 0 or 1" src/g_pass_skip.c 'if (q && q->op == G_ZEXT) {' 'if (q && (q->op == G_ZEXT || q->op == G_SEXT)) {' test-core-units
exact_mutant "skip: the two answers of a comparison changed round" src/g_pass_skip.c 'av[res] = one->res[0];' 'av[res] = zero->res[0];' test-core-units
exact_mutant "skip: both answers of a comparison given as 1" src/g_pass_skip.c 'c->args[res] = zero->res[0];' 'c->args[res] = one->res[0];' test-core-units
exact_mutant "one function at a time: the first region inside it not looked at" src/g_pass_mem.c 'r = r == f->body_rgn ? f->span.rlo : r + 1;' 'r = r == f->body_rgn ? f->span.rlo + 1 : r + 1;' test-core-units
exact_mutant "one function at a time: the last region inside it not looked at" src/g_pass_mem.c 'return r < f->span.rhi ? r : G_NONE;' 'return r + 1 < f->span.rhi ? r : G_NONE;' test-core-units
exact_mutant "one function at a time: its parameters not set in the tables" src/g_ir.c '    if (s->nparams > 0) memset(p + (size_t)s->params * size, fill, (size_t)s->nparams * size);' '' test-core-units
exact_mutant "one function at a time: what regions are given is not its own" src/g_ir.c 'if (ri->params + ri->nparams > s->vhi) s->vhi = ri->params + ri->nparams;' '' test-core-units
exact_mutant "the same text: constants not compared" src/g_pass_same.c 'return c->lo == d->lo && c->hi == d->hi;' 'return c != nullptr && d != nullptr;' test-core-units
exact_mutant "the same text: other operands taken for the same" src/g_pass_same.c '        if (v != w) return SAME_NO;' '' test-core-units
exact_mutant "the same text: other places taken for the same" src/g_pass_same.c ' || x->loc != y->loc ||' ' ||' test-core-units
exact_mutant "the same text: one of two modules longer" src/g_pass_same.c 'return n == o ? SAME_YES : SAME_NO;' 'return SAME_YES;' test-core-units
exact_mutant "printer: a value of the function before still has its number" src/g_print.c '    while (p->next > 0) p->num[p->given[--p->next]] = G_NONE;' '    p->next = 0;' test-core-units
exact_mutant "loads: known after a block though one way out does not know it" src/g_pass_mem.c 'if (!k) o->k[i].live = false;' 'if (!k) (void)0;' test-core-units
exact_mutant "loads: the last way out taken for all" src/g_pass_mem.c 'if (!same || !ld_before(x, k.val, o->start)) {' 'if (!ld_before(x, k.val, o->start)) {' test-core-units
exact_mutant "loads: a value made inside a block asked for after it" src/g_pass_mem.c 'if (!same || !ld_before(x, k.val, o->start)) {' 'if (!same) {' test-core-units
exact_mutant "loads: an arm that leaves taken for one that does not" src/g_pass_mem.c 'if (!ld_stays(x, rg, depth)) return;' '(void)ld_stays;' test-core-units
exact_mutant "loads: the way out to right behind the node taken for one further out" src/g_pass_mem.c 'ni->aux <= depth)) return true;' 'ni->aux < depth)) return true;' test-core-units
exact_mutant "loads: the next round forgotten" src/g_pass_mem.c 'if (ni->op == G_NEXT || (ni->op == G_EXIT && ni->aux <= depth))' 'if ((ni->op == G_EXIT && ni->aux <= depth))' test-core-units
exact_mutant "loads: a way out counted from one node too near" src/g_pass_mem.c 'if (ld_stays(x, ni->sub_rgn + k, depth + 1)) return true;' 'if (ld_stays(x, ni->sub_rgn + k, depth)) return true;' test-core-units
exact_mutant "layout: a loop over single numbers put on a boundary" src/l_layout.c 'in->width == 16 && k < in->nops' 'k < in->nops' test-core-tools
exact_mutant "layout: a loop over rows not put on a boundary" src/l_layout.c 'again |= to && to->reg == b;' '(void)to;' test-core-tools
exact_mutant "layout: what touches rows taken for a loop" src/l_layout.c 'out->rows[b] = again && wide;' 'out->rows[b] = wide;' test-core-tools
exact_mutant "lanes: rows that lie over each other" src/g_pass_lanes.c 'two(x, G_OR, low, high, G_TY_I1)' 'two(x, G_OR, two(x, G_OR, low, high, G_TY_I1), go, G_TY_I1)' test-core-units
exact_mutant "lanes: rounds that are no multiple of 16 bytes" src/g_pass_lanes.c 'num(x, G_TY_I64, 0ull - per)' 'num(x, G_TY_I64, 0ull - 1)' test-core-units
exact_mutant "lanes: fewer than 16 bytes" src/g_pass_lanes.c 'go = asks(x, G_ICMP_UGE, m, num(x, G_TY_I64, per));' 'go = asks(x, G_ICMP_UGE, m, num(x, G_TY_I64, 1));' test-core-units
exact_mutant "lanes: one round more than there are" src/g_pass_lanes.c 'if (r->until == TO_B && r->past) n' 'if (r->until == TO_B) n' test-core-units
exact_mutant "lanes: a condition that does not change not asked" src/g_pass_lanes.c '        if (!r[k].still) continue;
        const g_val c = first' '        if (!r[k].still || !x->copies) continue;
        const g_val c = first' test-core-units
exact_mutant "lanes: bytes added up in a wider number" src/g_pass_lanes.c 'return (p->op == G_OR || p->op == G_XOR) && z' 'return (p->op == G_OR || p->op == G_XOR || p->op == G_ADD) && z' test-core-units
exact_mutant "lanes: numbers gathered with their signs" src/g_pass_lanes.c 'z->op == G_ZEXT && bits_of' '(z->op == G_ZEXT || z->op == G_SEXT) && bits_of' test-core-units
exact_mutant "lanes: what was gathered ahead forgotten" src/g_pass_lanes.c 'x->begin[k] = g_node_result(dst, q, j++);' 'j++;' test-core-units
exact_mutant "lanes: lanes stored as if aligned" src/g_pass_lanes.c '3, &s, 1, 1, &io)' '3, &s, 1, x->bytes, &io)' test-core-units
exact_mutant "lanes: a row over itself one byte on" src/g_pass_lanes.c 'if (base_of(x, w->at) == base_of(' 'if (k > ROWS && base_of(x, w->at) == base_of(' test-core-units
exact_mutant "lanes: a memcpy that calls itself" src/g_pass_lanes.c '&& g_mod_sym(m, own)->kind == G_SK_FUNC;' '&& g_mod_sym(m, own)->kind == G_SK_FUNC && !m;' test-core-units
exact_mutant "lanes: a counter that falls taken for one that grows" src/g_pass_lanes.c 'g_val n = r->falls ? two' 'g_val n = r->falls && !r ? two' test-core-units
exact_mutant "lanes: volatile rows" src/g_pass_lanes.c 'if (ni->flags & G_NF_VOLATILE || x->nrows == ROWS)' 'if (x->nrows == ROWS)' test-core-units
exact_mutant "lanes: a sum that passes 2^64 at the first number" src/g_pass_lanes.c 'r->flip) to = b = two(x, G_XOR, b, all, G_TY_I64);' 'r->flip) to = b = all;' test-core-units
exact_mutant "readable: held past a call into C" src/g_pass_readable.c 'uint64_t after = calls_c(x, ni) ? 0 : live;' 'uint64_t after = live;' test-core-units
exact_mutant "readable: held into a loop that calls C" src/g_pass_readable.c 'ni->op == G_LOOP ? after : live);' 'live);' test-core-units
exact_mutant "readable: more bytes than stated" src/g_pass_readable.c 'g_orders_known(x->o, n, s->n, -(int64_t)at)' 'g_orders_known(x->o, n, s->n, 0)' test-core-units
exact_mutant "readable: of another row" src/g_pass_readable.c 'if (s && s->p == p && ((s->n' 'if (s && (s->p == p || k == 0) && ((s->n' test-core-units
exact_mutant "readable: a word that ends past them" src/g_pass_readable.c 's->n, -(int64_t)(at.at + len))' 's->n, -(int64_t)(at.at + 1))' test-core-units
exact_mutant "interpreter: readable not asked" src/g_run.c 'len ? access(x, get(x, ni, 0), len, 1' 'len ? access(x, get(x, ni, 0), 1, 1' test-core-units
exact_mutant "readable: left in what is done" src/g_pass_checks.c 'any = g_mod_node(m, (g_node){n})->op == G_READABLE;' 'any = false;' test-core-proofs
exact_mutant "words: a byte that is used again" src/g_pass_words.c '|| x->uses[ld->res] != 1) return false;' ') return false;' test-core-units
exact_mutant "words: ways out that differ" src/g_pass_words.c 'if (a->leaves_if != b->leaves_if || p->op != q->op || p->aux != q->aux ||' 'if (a->leaves_if != b->leaves_if || p->op != q->op ||' test-core-units
exact_mutant "seek: a loop from here with fewer than 16 bytes" src/g_pass_lanes.c 'asks(l, G_ICMP_UGE, bound, per), ty, 2' 'asks(l, G_ICMP_UGE, bound, num(l, G_TY_I64, 1)), ty, 2' test-core-units
exact_mutant "seek: 16 bytes past the end" src/g_pass_lanes.c 'const g_val last = two(l, G_SUB, bound, per, G_TY_I64);' 'const g_val last = two(l, G_SUB, bound, num(l, G_TY_I64, 15), G_TY_I64);' test-core-units
exact_mutant "seek: the last of the 16, not the first" src/g_pass_lanes.c 'op_of(l, G_CTZ, 0, &half' 'op_of(l, G_CLZ, 0, &half' test-core-units
exact_mutant "seek: one byte that both conditions must have, asked of either" src/g_pass_lanes.c '(ni->op == G_OR) == want ? G_AND : G_OR' 'G_AND' test-core-units
exact_mutant "seek: a run of one byte" src/g_pass_lanes.c '(!stops_at_same || !stays(x, v[1]))' '!stays(x, v[1])' test-core-units
exact_mutant "seek: nothing stated of a row" src/g_pass_lanes.c 'if (!g_reads_row(r, x->place[k], x->at[k], x->bound)) return G_OK;' '(void)r;' test-core-units
exact_mutant "seek: a byte further on forgotten" src/g_pass_lanes.c 'if (x->at[k]) begin[k] = two' 'if (x->at[k] > 1) begin[k] = two' test-core-units
exact_mutant "interpreter: slots of others die with a call" src/g_run.c 'r->objs[k].ctx == c && r->objs[k].call >= depth' '(r->objs[k].ctx == c || c + 1) && r->objs[k].call >= depth' test-core-units
exact_mutant "interpreter: a stack that is gone" src/g_run.c 'if (r->ctxs[c].live && find_id(r, r->ctxs[c].stack) < 0) {' 'if (false) {' test-core-units
exact_mutant "interpreter: a stack given again leaves who ran there" src/g_run.c '&& lo < r->ctxs[k].hi) end_ctx(r, k);' '&& lo < r->ctxs[k].hi && false) end_ctx(r, k);' test-core-units
exact_mutant "readable: holds over a swapctx" src/g_pass_readable.c ' || ni->op == G_SWAPCTX) return true;' ') return true;' test-core-units
exact_mutant "swapctx: r15 not kept" src/l_context.c '"\tmovq 56(%rsi), %r15\n"' '""' test-native-context
exact_mutant "swapctx: rbx not kept" src/l_context.c '"\tmovq 16(%rsi), %rbx\n"' '""' test-native-context
exact_mutant "newctx: a stack off sixteen" src/l_context.c '"\tandq $-16, %rsi\n"' '""' test-native-context
exact_mutant "swapctx, aarch64: d15 not kept" src/l_context.c '"\tldp d14, d15, [sp, #144]\n"' '""' test-a64-context
exact_mutant "swapctx, aarch64: x28 not kept" src/l_context.c '"\tldp x27, x28, [sp, #64]\n"' '""' test-a64-context
exact_mutant "swapctx, Windows: xmm15 not kept" src/l_context.c '"\tmovaps 144(%rsp), %xmm15\n"' '""' test-win-context
exact_mutant "swapctx, Windows: the system not told of the stack" src/l_context.c '"\tmovq %rax, %gs:8\n"' '""' test-win-context
exact_mutant "validator: swapctx takes no memory away" tests/gir_tv.py '"calli", "newctx", "swapctx"):
        return True' '"calli"):
        return True' test-core-proofs
exact_mutant "seek: done again where it was done" src/g_pass_lanes.c 'seeks(&x, n) && !sought(&x.l);' 'seeks(&x, n) && (!sought(&x.l) || n);' test-core-units
exact_mutant "validator: bytes read that were not" tests/gir_tv.py 'if c.get_id() not in known] + may_read(b_mod, a_mod)' 'if c.get_id() not in known]' test-core-proofs
exact_mutant "validator: readable past a call into C" tests/gir_tv.py '            mod.span += 1' '            mod.span += 0' test-core-proofs
exact_mutant "validator: any place taken for one that is stated" tests/gir_tv.py '    return z3.And(z3.UGE(n, nb), z3.ULE(addr - p, n - nb))' '    return z3.UGE(n, nb)' test-core-proofs
exact_mutant "validator: lanes ahead that go too far" tests/gir_tv.py 'show(z3.BoolVal(False), *here, *w)' 'pass' test-core-proofs
exact_mutant "validator: lanes ahead that read what is not stated" tests/gir_tv.py 'show(z3.Or(*(within(addr, v.size() // 8, p, k) for p, k in live)), *holds)' 'pass' test-core-proofs
exact_mutant "fill: up to and with the last" src/g_pass_fill.c 'if (p == G_ICMP_ULT || p == G_ICMP_NE)' 'if (p == G_ICMP_ULT || p == G_ICMP_ULE || p == G_ICMP_NE)' test-core-units
exact_mutant "fill: from any number on" src/g_pass_fill.c '|| k != 0) return false;' ') return false;' test-core-units
exact_mutant "fill: bytes that differ" src/g_pass_fill.c 'if ((k >> 8 * b & 0xFF) != x->byte) return false;' '(void)b;' test-core-units
exact_mutant "fill: as many bytes as rounds" src/g_pass_fill.c '    if (x->shift) {' '    if (x->shift > 3) {' test-core-units
exact_mutant "fill: a memset that calls itself" src/g_pass_fill.c 'g_mod_sym(m, own)->kind == G_SK_FUNC) return G_OK;' 'g_mod_sym(m, own)->kind == G_SK_FUNC) (void)0;' test-core-units
exact_mutant "inline: a call whose function has its address taken held for the only one" src/g_pass_inline.c 'if (op == G_SYMADDR && x) x->fn[ni->aux].taken = true;' '' test-core-units
exact_mutant "inline: slots brought into a recursion" src/g_pass_inline.c 'if (into->again && f->slots) return' 'if (false) return' test-core-units
exact_mutant "inline: a function copied into itself, the copies' values in one table" src/g_pass_inline.c 'c.map = x->self_map[selfs - 1], c.selfs' 'c.map = x->self_map[0], c.selfs' test-core-units
exact_mutant "inline: a function copied into itself over and over" src/g_pass_inline.c 'f->selfs > SELF_CALLS || ' '' test-core-units
exact_mutant "inline: a function with slots copied into itself" src/g_pass_inline.c 'f->self_tail || f->slots ||' 'f->self_tail ||' test-core-units
exact_mutant "inline: a tail call of itself made a call that needs stack" src/g_pass_inline.c 'f->self_tail || f->slots' 'f->slots' test-core-units
exact_mutant "inline: a function copied into itself with the values it was called with" src/g_pass_inline.c 'c.map[at(&c, body.params + k)] = args[k];' 'c.map[at(&c, body.params + k)] = selfs ? x->vmap[body.params + k] : args[k];' test-core-units
exact_mutant "validator: calls of itself followed to any depth" tests/gir_tv.py '0 < stack.count(callee.name) <= mod.unfold.get(callee.name, 0)' '0 < stack.count(callee.name) <= 3' test-core-proofs
exact_mutant "validator: calls left out though they may be made" tests/gir_tv.py 'mod.prune and never(act)' 'mod.prune' test-core-proofs
exact_mutant "two: a value that lives on overwritten without need" src/l_x64_two.c 'if (!m_live_at(l, b, after) && (a_on ||' 'if (m_live_at(l, b, after) && (a_on ||' test-core-tools
exact_mutant "two: a difference taken the other way round" src/l_x64_two.c 'if (two && !sub) {' 'if (two) {' test-isel
exact_mutant "two: a constant subtracted by adding it" src/l_x64_two.c 'sub ? -o[2].imm : o[2].imm' 'o[2].imm' test-isel
exact_mutant "two: a sum of narrow values and flags made without the flags" src/l_x64_two.c 'if (!a_on || in->nops != 3 || in->width < 4 ||' 'if (!a_on || in->width < 4 ||' test-isel
exact_mutant "carry: not equal held for equal" src/l_x64.c '*not = d->sub == G_ICMP_NE || d->sub == G_ICMP_UGE' '*not = d->sub == G_ICMP_UGE' test-isel
exact_mutant "carry: above taken for not below" src/l_x64.c '        ++*k;
        *not = !*not;' '        *not = !*not;' test-isel
exact_mutant "carry: above without the operands exchanged" src/l_x64.c '        uint32_t t = *a;
        *a = *b;
        *b = t;' '        ;' test-isel
exact_mutant "carry: above the largest constant" src/l_x64.c '*k < 0 || *k >= INT32_MAX' '*k < 0' test-isel
exact_mutant "carry: the bit added where it is subtracted" src/l_x64.c 'sub == not ? T_X64_ADC : T_X64_SBB' '!not ? T_X64_ADC : T_X64_SBB' test-isel
exact_mutant "count: another value given besides" src/g_pass_count.c 'if (*which != G_NONE || (sum' 'if ((sum' test-core-units
exact_mutant "count: any sum of the arm" src/g_pass_count.c '(a != si->res || b != g_mod_arg(m, si, 0))' '(a != si->res)' test-core-units
exact_mutant "count: any constant taken for one" src/g_pass_count.c 'return c->lo == 1 && c->hi == 0;' 'return c->hi == 0;' test-core-units
exact_mutant "count: two ways out to two places" src/g_pass_count.c 'e->aux != y->aux + 1' 'false' test-core-units
exact_mutant "count: any bit taken for a comparison" src/g_pass_count.c 'return d->op == G_ICMP && (!carry' 'return (!carry' test-core-units
exact_mutant "count: a sum by a comparison the carry does not hold" src/g_pass_count.c '(!carry || d->sub' '(carry || !carry || d->sub' test-core-units
exact_mutant "count: one of two bits chosen" src/g_pass_count.c '|| ty == G_TY_I1 || ty == G_TY_I128) return false;' '|| ty == G_TY_I128) return false;' test-core-units
exact_mutant "count: the other of two values" src/g_pass_count.c 'vmap[v], vmap[g_mod_arg(src, y, which)]}' 'vmap[g_mod_arg(src, y, which)], vmap[v]}' test-core-units
exact_mutant "count: the way out of the value chosen one region short" src/g_pass_count.c 'g_b_exit(b, ni->aux, a, ni->nargs)' 'g_b_exit(b, 0, a, ni->nargs)' test-core-units
exact_mutant "overflow: not told though asked for" src/g_pass_aegraph.c 'if (!x->asked[ni->res + 1]) {' 'if (!x->asked[ni->res]) {' test-core-units
exact_mutant "overflow: a difference either way round" src/g_pass_aegraph.c 'if (without_overflow((g_op)ni->op) != G_SUB && k.args' 'if (k.args' test-core-units
exact_mutant "overflow: a sum the other way round made again" src/g_pass_aegraph.c '&& k.args[0] > k.args[1]) {' '&& false) {' test-core-units
exact_mutant "overflow: made on another way taken for made here" src/g_pass_aegraph.c '    k.def_rgn = sk_id;' '    k.def_rgn = x->body_rgn;' test-core-units
exact_mutant "overflow: with a sign and without taken for one" src/g_pass_aegraph.c '{.kind = AE_PURE, .op = ni->op, .sub = ni->sub, .flags = ni->flags, .pinned = 1' '{.kind = AE_PURE, .op = (uint8_t)without_overflow((g_op)ni->op), .sub = ni->sub, .flags = ni->flags, .pinned = 1' test-core-units
exact_mutant "overflow: what was made before not looked for" src/g_pass_aegraph.c 'if (before != G_NONE) {' 'if (false) {' test-core-units
exact_mutant "overflow: any constant taken for two" src/l_x64.c '(!mul || k == 2)) {' '(!mul || k > 0)) {' test-isel
exact_mutant "overflow: twice a number with a sign by the carry" src/l_x64.c 'overflow_bit(x, ni, sg ? T_CC_O : T_CC_B, fl));
            bind(x, res, v);' 'overflow_bit(x, ni, T_CC_B, fl));
            bind(x, res, v);' test-isel
exact_mutant "overflow: a constant less a number the other way round" src/l_x64.c 'with_k(x, ni, !sub, &kv, &k) && (!mul' 'with_k(x, ni, true, &kv, &k) && (!mul' test-isel
exact_mutant "overflow: the constant subtracted by adding it" src/l_x64.c 'emit(x, sub ? T_X64_SUB : T_X64_ADD, nb, 0, (const m_opnd[]){DT(v), U(r), mul' 'emit(x, T_X64_ADD, nb, 0, (const m_opnd[]){DT(v), U(r), mul' test-isel
exact_mutant "sets: an answer about another value given out of a region" src/g_pass_sets.c 'if (i->is == IS_BIT && !settle(w, i->x)) return false;' '' test-core-units
exact_mutant "strength: a product with what the loop changes" src/g_pass_strength.c '|| within(m, region_of(m, p.by), body)) continue;' '|| (false && within(m, region_of(m, p.by), body))) continue;' test-core-units
exact_mutant "strength: a step of another size taken for one" src/g_pass_strength.c 'if (p[k].step != 1) {' 'if (false) {' test-core-units
exact_mutant "strength: a counter that counts down taken for one that counts up" src/g_pass_strength.c 'if (a->op == G_SUB) *step = 0 - *step;' '' test-core-units
exact_mutant "strength: the product begins with n" src/g_pass_strength.c 'vmap[p[k].by], vmap[p[k].init], &x->vals[k]' 'vmap[p[k].by], vmap[p[k].by], &x->vals[k]' test-core-units
exact_mutant "walk: a sum asked for besides" src/g_pass_walk.c 'if (!a || a->op != G_ADD || x->uses[v] != 1) return false;' 'if (!a || a->op != G_ADD) return false;' test-core-units
exact_mutant "walk: a place asked for besides" src/g_pass_walk.c 'a->op != G_SHL || x->uses[v] != 1 ||' 'a->op != G_SHL ||' test-core-units
exact_mutant "walk: a row the loop changes" src/g_pass_walk.c '&& before(m, s->row, body) && grows' '&& grows' test-core-units
exact_mutant "walk: a step the loop changes" src/g_pass_walk.c '|| (!number(m, by, &c) && !before(m, by, body))) continue;' ') continue;
        (void)c;' test-core-units
exact_mutant "walk: an address not every round makes" src/g_pass_walk.c 'return !(around(m, body, n) >> 63);' 'return around(m, body, n) || true;' test-core-units
exact_mutant "walk: a block left early taken for one gone through" src/g_pass_walk.c 'ways |= (in & 1ull << 63) | (in & ~(1ull << 63)) >> 1;' 'ways |= in & 1ull << 63;' test-core-units
exact_mutant "walk: the pointer begins at the row" src/g_pass_walk.c 'vmap[s[k].row], vmap[s[k].init], &v' 'vmap[s[k].row], vmap[s[k].row], &v' test-core-units
exact_mutant "walk: the pointer grows by the count, not by its bytes" src/g_pass_walk.c 'c <<= s[k].shift;' '' test-core-units
exact_mutant "walk: a loop around another" src/g_pass_walk.c 'if (ni->op == G_LOOP) return false;' 'if (ni->op == G_LOOP) continue;' test-core-units
exact_mutant "walk: more values than a loop has registers for" src/g_pass_walk.c 'nparams + have > MOST' 'nparams + have > 99' test-core-units
exact_mutant "literal: what a call does with an address not looked at" src/g_pass_literal.c '&& ro[g_mod_rgn(m, (g_region){s->body})->params + k];' '&& (true || g_mod_rgn(m, (g_region){s->body})->params + k);' test-core-units
exact_mutant "literal: a pointer carried round a loop not followed" src/g_pass_literal.c 'if (to != G_NONE) return ro[to + k];' 'if (to != G_NONE) return true;' test-core-units
exact_mutant "literal: a sum with an address not followed" src/g_pass_literal.c 'return k == 0 && ro[ni->res];' 'return k == 0;' test-core-units
exact_mutant "literal: a C function given an address taken for one that only reads" src/g_pass_literal.c 'return s->kind == G_SK_FUNC && !s->pabi' 'return s->kind != G_SK_FUNC ? true : !s->pabi' test-core-units
exact_mutant "literal: a volatile load taken for any other" src/g_pass_literal.c 'case G_LOAD: return !(ni->flags & G_NF_VOLATILE);' 'case G_LOAD: return true;' test-core-units
exact_mutant "literal: a load past the end" src/g_pass_literal.c '|| p.at > s->nbytes || s->nbytes - p.at < w / 8) return false;' '|| p.at >= s->nbytes) return false;' test-core-units
exact_mutant "literal: the bytes the other way round" src/g_pass_literal.c '<< (8 * k);' '<< (8 * (w / 8 - 1 - k));' test-core-units
exact_mutant "literal: a loop that reads no literal unrolled" src/g_pass_literal.c 'if (x->reads == 0) return NONE;' '' test-core-units
exact_mutant "literal: one copy too few" src/g_pass_literal.c 'k <= x->rounds[n]; k++' 'k < x->rounds[n]; k++' test-core-units
exact_mutant "literal: both arms of a decided if taken for possible" src/g_pass_literal.c 'if (!c.is || k == (c.at ? 0 : 1))' 'if (c.is || !c.is)' test-core-units
exact_mutant "literal: the arm not taken looked at" src/g_pass_literal.c 'k == (c.at ? 0 : 1)' 'k == (c.at ? 1 : 0)' test-core-units
exact_mutant "inline: a short literal given to a callee counts for nothing" src/g_pass_inline.c 'loops + given_literal(dst, av, ni.nargs)' 'loops + (given_literal(dst, av, ni.nargs) && false)' test-core-proofs
exact_mutant "validator: bytes somebody writes taken for a literal" tests/gir_tv.py 'return {s: raw for s, raw in mod.data.items() if s not in lost}' 'return dict(mod.data)' test-core-proofs
exact_mutant "ask: a function with one call of itself" src/g_pass_ask.c 'si->body, s) < CALLS' 'si->body, s) < 1' test-core-units
exact_mutant "ask: a store before the question done twice" src/g_pass_ask.c 'return checks && (op == G_TRAPIF' 'return checks && (op == G_STORE || op == G_TRAPIF' test-core-units
exact_mutant "ask: a volatile load done twice" src/g_pass_ask.c '(op == G_LOAD && !(ni->flags & G_NF_VOLATILE))' 'op == G_LOAD' test-core-units
exact_mutant "ask: the way out taken for the other" src/g_pass_ask.c 'g_b_init(&in, dst, arm[1 - x->way]);' 'g_b_init(&in, dst, arm[1]);' test-core-units
exact_mutant "ask: a question of any length" src/g_pass_ask.c '++cost > BEFORE' '(++cost > BEFORE && cost > 90)' test-core-units
exact_mutant "ask: a way out of any length" src/g_pass_ask.c '++cost > LEAVING' '(++cost > LEAVING && cost > 90)' test-core-units
exact_mutant "ask: asked again in every round" src/g_pass_ask.c '|| was_asked(src, n)) return G_OK;' '|| (was_asked(src, n) && false)) return G_OK;' test-core-units
exact_mutant "ask: a call behind an if asked again" src/g_pass_ask.c 'if (last != G_NONE) return node(m, last)->op == G_IF;' 'if (last != G_NONE) return false;' test-core-units
exact_mutant "ask: values given to more than a return" src/g_pass_ask.c '&& q->next != G_NONE && node(m, q->next)->op == G_RETURN' '&& q->next != G_NONE' test-core-units
exact_mutant "ask: the call goes on from before the checks" src/g_pass_ask.c 'av[ni->nargs - 1] = x->state;' '' test-core-units
exact_mutant "passes: one that runs once runs again" src/g_pass.c 'if (i < once) continue;' 'if (i < once && false) continue;' test-core-units
exact_mutant "validator: a store before the question done twice" tests/gir_tv.py '"trunc", "bitcast", "addo", "subo", "mulo", "fact", "readable", "trapif", "load"}' '"trunc", "bitcast", "addo", "subo", "mulo", "fact", "readable", "trapif", "load", "store"}' test-core-proofs
exact_mutant "merge: a counter kept for what nobody asks for" src/g_pass_merge.c 'if (!wanted) continue;' '(void)wanted;' test-core-units
exact_mutant "validator: a condition that may hold taken for false" tests/gir_tv.py 'if z3.is_false(when):' 'if not z3.is_true(when):' test-core-proofs
exact_mutant "validator: a guess of a product taken for shown" tests/gir_tv.py 'any(g is p for p in products) and by_cases(clear(c), clear(when))' 'any(g is p for p in products)' test-core-proofs
exact_mutant "order: a sum taken for one that does not go round" src/g_pass_order.c 'if (!sure && (down ? lowest(x, a) < k : highest(x, a) > top - k)) return G_OK;' '' test-core-units
exact_mutant "order: a sum of two taken for one that does not go round" src/g_pass_order.c 'if (!sure && (ha > top || hb > top - ha)) return G_OK;' '' test-core-units
exact_mutant "order: a difference taken for one that does not go round" src/g_pass_order.c 'if (!sure && !known(x, b, a, 0)) return G_OK;' '' test-core-units
exact_mutant "order: a signed comparison read unsigned" src/g_pass_order.c 'return highest(x, a) <= top / 2 && highest(x, b) <= top / 2;' 'return highest(x, a) <= top && highest(x, b) <= top;' test-core-units
exact_mutant "order: below and at most confused in what is learned" src/g_pass_order.c 'case G_ICMP_ULE: return is ? below(x, a, b, 0) : below(x, b, a, -1);' 'case G_ICMP_ULE: return is ? below(x, a, b, -1) : below(x, b, a, -1);' test-core-units
exact_mutant "order: below and at most confused in what is asked" src/g_pass_order.c 'case G_ICMP_UGE: return known(x, a, b, -1);' 'case G_ICMP_UGE: return known(x, a, b, 0);' test-core-units
exact_mutant "order: one side of an or is enough" src/g_pass_order.c 'is_false(x, a, depth + 1) && is_false(x, b, depth + 1)' '(is_false(x, a, depth + 1) || is_false(x, b, depth + 1))' test-core-units
exact_mutant "order: an and that is not 1 has neither side 1" src/g_pass_order.c '(ni->op == G_AND && is)' '(ni->op == G_AND)' test-core-units
exact_mutant "order: a guess not asked where the loop begins" src/g_pass_order.c 'ask(x, body->params + k, g_mod_arg(x->m, ni, k));' '(void)0;' test-core-units
exact_mutant "order: a guess not asked where a round ends" src/g_pass_order.c 'given != G_NONE && k < ni->nargs' 'given != G_NONE && ni->op != G_NEXT && k < ni->nargs' test-core-units
exact_mutant "order: a guess not asked where a region is left" src/g_pass_order.c 'given != G_NONE && k < ni->nargs' 'given != G_NONE && ni->op != G_EXIT && k < ni->nargs' test-core-units
exact_mutant "order: the first walk is the last" src/g_pass_order.c 'if (e != G_OK || (!x->changed && (!x->visit || x->telling))) return e;' 'if (e != G_OK || !x->visit || x->telling) return e;' test-core-units
exact_mutant "order: told before the guesses hold" src/g_pass_order.c '    x->telling = false;
    for' '    x->telling = true;
    for' test-core-units
exact_mutant "order: what an arm taught kept behind it" src/g_pass_order.c 'walk(x, ni->sub_rgn + k, from, to);
                back_to(x, was);' 'walk(x, ni->sub_rgn + k, from, to);
                (void)was;' test-core-units
exact_mutant "order: the arm that does not come back held for the one that does" src/g_pass_order.c 'e = learn(x, c, back, 0);' 'e = learn(x, c, !back, 0);' test-core-units
exact_mutant "order: something learned where both arms come back" src/g_pass_order.c 'if (e == G_OK && back != comes_back(x->m, ni->sub_rgn + 1, 0))' 'if (e == G_OK)' test-core-units
exact_mutant "order: a fact past the end taken for one from 0" src/g_pass_order.c 'if (most(x, v) && lo <= hi && (e = bounds(x, v, lo, hi)) == G_OK)' 'if (most(x, v) && (e = bounds(x, v, lo <= hi ? lo : 0, hi)) == G_OK)' test-core-units
exact_mutant "order: a remainder at most what divides" src/g_pass_order.c 'at_most(x, r, b, -1) : e;' 'at_most(x, r, b, -2) : e;' test-core-units
exact_mutant "order: a trunc keeps the number" src/g_pass_order.c 'if (highest(x, a) > most(x, r)) return G_OK;' '' test-core-units
exact_mutant "order: a product past the end" src/g_pass_order.c 'return ha == 0 || highest(x, b) <= top / ha;' 'return ha == 0 || highest(x, b) - 1 <= top / ha;' test-core-units
exact_mutant "order: the product of a mulo asked as its bit" src/g_pass_order.c '        if (c == ni->res || top == 0) return false;
        const uint64_t ha = highest(x, a);
        return ha == 0' '        if (top == 0) return false;
        const uint64_t ha = highest(x, a);
        return ha == 0' test-core-units
exact_mutant "order: the longest way taken" src/g_pass_order.c 'x->far[to] <= far) continue;' 'x->far[to] >= far) continue;' test-core-units
exact_mutant "validator: a sum named without its own number" tests/gir_tv.py '(x, d - rest if by == 1 else rest - d)' '(x, -rest if by == 1 else rest)' test-core-proofs
exact_mutant "validator: repeated sums not named" tests/gir_tv.py 'if once and longer > most:' 'if False:' test-core-proofs
exact_mutant "validator: a check that is gone and not shown" tests/gir_tv.py 'if id(nd) in self.gone and not self.holds(c):' 'if False:' test-core-proofs
exact_mutant "validator: a check that is gone learned from first" tests/gir_tv.py '                if id(nd) in self.gone and not self.holds(c):
                    self.left.append((nd, "it may fire" if self.res == z3.sat else "no answer in time"))
                sol.add(c)' '                sol.add(c)
                if id(nd) in self.gone and not self.holds(c):
                    self.left.append((nd, "it may fire" if self.res == z3.sat else "no answer in time"))' test-core-proofs
exact_mutant "validator: guesses of the order taken for shown" tests/gir_tv.py 'if g not in self.false and not self.holds(self.claim(g, value)):' 'if False:' test-core-proofs
exact_mutant "validator: another program besides the checks" tests/gir_tv.py '            if b.op != "trapif":
' '            if False:
' test-core-proofs
exact_mutant "order: the sum of an addo learned from as its bit" src/g_pass_order.c '!is && c != ni->res)' '!is)' test-core-units
exact_mutant "sets: a run one longer" src/g_pass_sets.c 'from ? q->lo : q->hi - q->lo, 0, &k)' 'from ? q->lo : q->hi - q->lo + 1, 0, &k)' test-core-units
exact_mutant "sets: a table one place off" src/g_pass_sets.c 'v++) q->bits |= 1ull << v;' 'v++) q->bits |= 2ull << v;' test-core-units
exact_mutant "sets: what is not in the table answered as if it were" src/g_pass_sets.c 'g_b_iconst(&in, want, q->turned, 0, &v)' 'g_b_iconst(&in, want, !q->turned, 0, &v)' test-core-units
exact_mutant "sets: the table not turned" src/g_pass_sets.c 'q->turned ? ~q->bits & ones : q->bits' 'q->bits & ones' test-core-units
exact_mutant "sets: a table of 65 numbers" src/g_pass_sets.c 'if (hi - lo > 63) return false;' 'if (hi - lo > 64) return false;' test-core-units
exact_mutant "sets: both arms walked with all that comes" src/g_pass_sets.c '!both(at, &no, &way[1])' '!both(at, at, &way[1])' test-core-units
exact_mutant "sets: an exit gives its value for every x" src/g_pass_sets.c '!both(&s, at, &here)' '!both(&s, &s, &here)' test-core-units
exact_mutant "sets: what left does not count as gone" src/g_pass_sets.c '    *at = f->at;
' '' test-core-units
exact_mutant "sets: a signed comparison read unsigned" src/g_pass_sets.c '    default: return false;
    }
    if (turned)' '    default: (void)add(&r, 0, k); break;
    }
    if (turned)' test-core-units
exact_mutant "sets: two values taken for one" src/g_pass_sets.c 'if (w->x != G_NONE || w->seen[x] == w->walk ||' 'if (w->x != G_NONE) return true;
    if (w->seen[x] == w->walk ||' test-core-units
exact_mutant "sets: an answer other than 0 and 1 taken for 1" src/g_pass_sets.c 'v->is == IS_NUMBER && v->k <= 1' 'v->is == IS_NUMBER' test-core-units
exact_mutant "sets: a question about the answer not turned" src/g_pass_sets.c 'else if (zero) return others(&v->s, w->top, &out->s);' 'else if (zero) out->s = v->s;' test-core-units
exact_mutant "sets: an if that leaves taken away" src/g_pass_sets.c 'if (ci->op == G_EXIT) {' 'if (ci->op == G_RETURN) continue;
            if (ci->op == G_EXIT) {' test-core-units
exact_mutant "sets: a state used twice" src/g_pass_sets.c 'i->is == IS_STATE && w->seen[v] == w->walk ? i->x : v' 'i->is == IS_STATE ? i->x : v' test-core-units
exact_mutant "the way that ends the function kept in the line" src/l_layout.c 'if (et != ends(x, o)) return et ? w / 8 : w * 7 / 8;' '(void)et;' test-core-tools
exact_mutant "equal taken for likely" src/l_layout.c '(cc == x->t->cceq) == (j == 0) ? w * 3 / 8 : w * 5 / 8' '(cc == x->t->cceq) == (j == 0) ? w * 5 / 8 : w * 3 / 8' test-core-tools
exact_mutant "order: a remainder of what is at most taken for the number" src/g_pass_order.c 'known(x, a, b, -1) ? LEFT_SAME' 'known(x, a, b, 0) ? LEFT_SAME' test-core-units
exact_mutant "order: a remainder by a comparison though the number may be larger" src/g_pass_order.c '(known(x, a, b, 0) && ((ni->flags' '(known(x, a, b, 1) && ((ni->flags' test-core-units
exact_mutant "order: a remainder that would trap at 0" src/g_pass_order.c '((ni->flags & G_NF_NT) || lowest(x, b) > 0)' 'true' test-core-units
exact_mutant "order: a remainder never guessed of" src/g_pass_order.c 'if (ni->op == G_ICMP || ni->op == G_REM_U) {' 'if (ni->op == G_ICMP) {' test-core-units
exact_mutant "order: the state of a remainder left out not handed on" src/g_pass_order.c 'if (f != GOES && ni->nres > 1)' 'if (false)' test-core-units
exact_mutant "order: a remainder that gives the end at the end" src/g_pass_order.c 'g_b_op(b, G_ICMP, G_ICMP_EQ, 0, a, 2, &bit' 'g_b_op(b, G_ICMP, G_ICMP_NE, 0, a, 2, &bit' test-core-units
exact_mutant "order: what is made for a remainder not followed" src/g_pass_order.c 'known(x, c, end, 0) && lowest(x, end) > 0 ?' 'false ?' test-core-units
exact_mutant "order: what is made for a remainder known one way round only" src/g_pass_order.c 'if (q0 != c && q1 != c) return G_OK;' 'if (q0 != c) return G_OK;' test-core-units
exact_mutant "order: a select that asks for another value than it gives" src/g_pass_order.c 'if (q0 != c && q1 != c) return G_OK;' '' test-core-units
exact_mutant "order: what is made for a remainder below a 0" src/g_pass_order.c "known(x, c, end, 0) && lowest(x, end) > 0 ?" "known(x, c, end, 0) ?" test-core-units
exact_mutant "validator: a remainder left out and not shown" tests/gir_tv.py 'if id(nd) in self.gone:  # x rem.u n' 'if False:  # x rem.u n' test-core-proofs
exact_mutant "validator: a remainder at most taken for below" tests/gir_tv.py 'z3.ULT(x, n) if self.gone[id(nd)] == "below"' 'z3.ULE(x, n) if self.gone[id(nd)] == "below"' test-core-proofs
exact_mutant "validator: a remainder by a 0 that would trap" tests/gir_tv.py 'z3.Or(n != 0, z3.BoolVal(nd.op.endswith(".nt")))' 'z3.BoolVal(True)' test-core-proofs
exact_mutant "validator: any number at the end of a ring" tests/gir_tv.py 'and parse_int_lit(q[1].args[0]) == 0 and' 'and' test-core-proofs
exact_mutant "apart: one of two things not asked" src/g_pass_apart.c 'for (unsigned i = 0; i < k; i++) {' 'for (unsigned i = 1; i < k; i++) {' test-core-units
exact_mutant "apart: both of two asked for either" src/g_pass_apart.c 'return ni->op == G_OR ? ni : nullptr;' 'return ni->op == G_OR || ni->op == G_AND ? ni : nullptr;' test-core-units
exact_mutant "apart: more things than there is room for" src/g_pass_apart.c 'if (k > MOST) return G_OK;' '' test-core-units
exact_mutant "apart: the first check not waited for" src/g_pass_apart.c '(g_trap){ni->aux}, st, &st);' '(g_trap){ni->aux}, vmap[g_mod_arg(src, ni, 1)], &st);' test-core-units
exact_mutant "passes: what comes behind the rounds comes in them" src/g_pass.c 'if (after != (p->settled == G_PASS_AFTER)) continue;' '' test-core-units
exact_mutant "passes: nothing comes behind rounds cut short" src/g_pass.c 'after = settled || st.rounds == eff.max_rounds;' 'after = settled || st.rounds == eff.max_rounds; if (after && !settled) break;' test-core-units
exact_mutant "x86-64 selection: an address made outside a loop folded inside" src/l_x64.c "if (up == G_NONE || g_mod_node(x->g, (g_node){up})->op == G_LOOP) return false;" "if (up == G_NONE) return false;" test-core-tools
exact_mutant "x86-64 selection: an address folded in its own region alone" src/l_x64.c 'd->op == G_SLOT || (d->op == G_PTRADD && as_often(x, u->rgn, d->rgn));' 'd->op == G_SLOT || (d->op == G_PTRADD && same_rgn);' test-core-tools
exact_mutant "late: a sum moved into a loop" src/g_pass_late.c 'if (up == G_NONE || node(m, up)->op == G_LOOP) return false;' 'if (up == G_NONE) return false;' test-core-units
exact_mutant "late: a sum moved though it is asked for besides" src/g_pass_late.c 'else x.asked[s] = UINT8_MAX;' '' test-core-units
exact_mutant "skip: numbers with a sign held as if without" src/g_pass_skip.c 'if (sign) k ^= half;' '(void)sign; if (false) k ^= half;' test-core
exact_mutant "skip: the way of the other answer" src/g_pass_skip.c 'arm = w == YES ? 0 : 1;' 'arm = w == YES ? 1 : 0;' test-core
exact_mutant "skip: a value the way did not compute" src/g_pass_skip.c 'if ((av[k] = way_value(x, x->late[k])) == G_NONE) return G_OK;' 'if ((av[k] = way_value(x, x->late[k])) == G_NONE) av[k] = of(x, x->late[k]);' test-core-units
exact_mutant "skip: the answer of one arm held in the other" src/g_pass_skip.c 'if (n->op == G_IF) e = learn(x, n->args[0], k == 0);' 'if (n->op == G_IF) e = learn(x, n->args[0], true);' test-core
exact_mutant "skip: one answer of several ways taken for that of all" src/g_pass_skip.c 'x->ask && !x->unsure && !x->yes != !x->no' 'x->ask && !x->yes != !x->no' test-core
exact_mutant "skip: regions deeper than G-IR holds" src/g_pass_skip.c 'if (depth + 1 + h > G_MAX_DEPTH) return G_OK;' 'if (depth + 1 + h > 2 * G_MAX_DEPTH) return G_OK;' test-core
exact_mutant "skip: a check nobody reaches left out without a word" src/g_pass_skip.c 'if (c->op == G_TRAPIF) {' 'if (false) {' test-core
exact_mutant "short: what may trap or be proved by the first if moved before it" src/g_pass_short.c 'ni->nres == 0 || (ni->flags & G_NF_NT)' 'ni->nres == 0' test-core
exact_mutant "short: an arm with a second way out joined" src/g_pass_short.c 'if (ni->op == G_EXIT && ni->aux == depth) return true;' 'if (ni->op == G_EXIT && ni->aux == depth) return false;' test-core
exact_mutant "short: constants compared as if unsigned" src/g_pass_short.c 'p <= G_ICMP_SGE ? 1ull << (bits - 1) : 0;' 'p <= G_ICMP_SGE ? 0ull << (bits - 1) : 0;' test-core
exact_mutant "short: the way the constant does not lead to" src/g_pass_short.c 'j->way = !(j->cond' 'j->way = (j->cond' test-core
exact_mutant "short: regions deeper than G-IR holds" src/g_pass_short.c '(d1 > d2 ? d1 : d2) > G_MAX_DEPTH) return false;' '(d1 > d2 ? d1 : d2) > 2 * G_MAX_DEPTH) return false;' test-core
exact_mutant "aegraph: a remainder known by a bias of another power" src/g_pass_aegraph.c 'c.hi == 0 && c.lo == bits - *k) return true;' 'c.hi == 0) return true;' test-core
exact_mutant "aegraph: the low bits of a remainder by the next power" src/g_pass_aegraph.c 'u128_shl((u128){1, 0}, k, ab)' 'u128_shl((u128){1, 0}, k - 1, ab)' test-core
exact_mutant "aegraph: a constant moved over == with its sign wrong" src/g_pass_aegraph.c 'plus ? u128_sub(c1, c, ab)' '!plus ? u128_sub(c1, c, ab)' test-core
exact_mutant "aegraph: shr.s left out below a shift that keeps more than the sign" src/g_pass_aegraph.c 'if (h1 && (c1.lo & (bits - 1u)) == bits - 1u) { /* the sign' 'if (h1 && (c1.lo & (bits - 1u)) >= bits - 2u) { /* the sign' test-core
exact_mutant "selection: a test of the low half for a constant with high bits" src/l_x64.c 'if (k >= 0 && k <= INT32_MAX) w = 4;' 'if (k <= INT32_MAX) w = 4;' test-isel
exact_mutant "selection: an and made and then compared with 0" src/l_x64.c '? LZ_TST : LZ_NO;' '? LZ_NO : LZ_NO;' test-core
exact_mutant "selection: a constant minus a value read as neg" src/l_x64.c 'kval(x, g_mod_arg(x->g, ni, 0), &k) && k == 0) { /* 0 - b */' 'kval(x, g_mod_arg(x->g, ni, 0), &k)) { /* 0 - b */' test-isel
exact_mutant "aarch64 selection: a constant minus a value read as neg" src/l_a64.c 'known(x, g_mod_arg(x->g, ni, 0), &k) && k == 0) {' 'known(x, g_mod_arg(x->g, ni, 0), &k)) {' test-a64
exact_mutant "a validator that lets the output leave its objects" tests/gir_tv.py 'to_prove = [(at, c) for at, c in a_mod.bounds if c.get_id() not in known]' 'to_prove = []' test-core
exact_mutant "a validator that keeps a slot unknown code was given" tests/gir_tv.py 'if root == OUT or root in shown:' 'if root == OUT:' test-core
exact_mutant "a validator that takes accesses half over each other as apart" tests/gir_tv.py 'if how == "store" and align >= nb and to_align >= n:' 'if how == "store":' test-core
exact_mutant "a validator whose loops end in none of their ways" tests/gir_tv.py '*([how == 0] if 0 in can else []),' '' test-core
exact_mutant "a validator that takes a quotient for a remainder" tests/gir_tv.py 'f"blur_{kind}_{len(new)}"' 'f"blur_{len(new)}"' test-core
exact_mutant "a validator with a wrong remainder by a power of 2" tests/gir_tv.py '& bv_val(-(1 << k), w))' '& bv_val(-(2 << k), w))' test-core

exact_mutant "no libc: the kernel's fourth argument left where C has it" src/rt/floor_x86-64.s '	movq %r8, %r10' '	movq %r8, %rcx' test-rt-x86-64
exact_mutant "no libc: the sixth argument of a system call read from the wrong place" src/rt/floor_x86-64.s '8(%rsp), %r9' '(%rsp), %r9' test-rt-x86-64
exact_mutant "no libc: the environment one word early" src/rt/start-none_x86-64.s 'leaq 8(%rsi,%rdi,8), %rdx' 'leaq (%rsi,%rdi,8), %rdx' test-rt-x86-64
exact_mutant "no libc: lowend's own code calling the program's write" src/lowend_main.c 'if (si->kind != G_SK_EXTERN || (si->len > 5' 'if (true || (si->len > 5' test-rt-x86-64
exact_mutant "no libc: memset that gives back the end" src/rt/memset_x86-64.s '	movq %rdi, %rax' '	leaq (%rdi,%rdx), %rax' test-none-mem-x86-64
exact_mutant "no libc: memcpy one byte short" src/rt/memcpy_x86-64.s 'movups %xmm3, -32(%rdi,%rdx)' 'movups %xmm3, -31(%rdi,%rdx)' test-none-mem-x86-64
exact_mutant "no libc: memcpy that stops a round early" src/rt/memcpy_x86-64.s 'leaq -64(%rcx), %rdx' 'leaq -128(%rcx), %rdx' test-none-mem-x86-64
exact_mutant "no libc: memset that writes past the end" src/rt/memset_x86-64.s 'subq $64, %rcx' 'subq $48, %rcx' test-none-mem-x86-64
exact_mutant "no libc: memcpy that reads 8 bytes where 5 are" src/rt/memcpy_x86-64.s '	movl (%rsi), %ecx' '	movq (%rsi), %rcx' test-none-mem-x86-64
exact_mutant "no libc, aarch64: the sixth argument of a system call forgotten" src/rt/floor_aarch64.s '	mov x5, x6' '	mov x5, xzr' test-rt-aarch64
exact_mutant "no libc, aarch64: the environment one word late" src/rt/start-none_aarch64.s '	add x2, x2, #8' '	add x2, x2, #16' test-rt-aarch64
exact_mutant "no libc: memmove always from the front" src/rt/memmove_x86-64.s '	jb .Lback' '	nop' test-none-mem-x86-64
exact_mutant "no libc: memmove that writes the front before the rounds" src/rt/memmove_x86-64.s '	leaq 16(%rdi), %rcx' '	leaq 16(%rdi), %rcx; movups %xmm0, (%rdi); movups %xmm2, 16(%rdi)' test-none-mem-x86-64
exact_mutant "no libc, aarch64: memmove from the back one round short" src/rt/memmove_aarch64.s '	add x6, x0, #64' '	add x6, x0, #128' test-none-mem-aarch64
exact_mutant "no libc, Windows: memmove from the back for what lies before" src/rt/memmove_x86-64-windows.s '	jb .Lback' '	jae .Lback' test-none-mem-x86-64-windows
exact_mutant "no libc: memmove left out of the library" src/lowend_main.c '        if (none) parts[n++] = PART("memmove.o", "memmove", rt_memmove_x86_64, nullptr);' '' test-rt-x86-64
exact_mutant "no libc, aarch64: memcpy that stops a round early" src/rt/memcpy_aarch64.s '	sub x6, x4, #64' '	sub x6, x4, #128' test-none-mem-aarch64
exact_mutant "no libc, aarch64: memcpy that reads 8 bytes where 5 are" src/rt/memcpy_aarch64.s '	ldr w5, [x1]' '	ldr x5, [x1]' test-none-mem-aarch64
exact_mutant "no libc, aarch64: memset that writes past the end" src/rt/memset_aarch64.s '	sub x6, x4, #64' '	sub x6, x4, #48' test-none-mem-aarch64
exact_mutant "no libc, Windows: two quotes read as one after a backslash" src/rt/args.gir '%t2: i1 = and %t1, %even' '%t2: i1 = and %t1, %t1' test-none-args
exact_mutant "no libc, Windows: the text of the arguments over the end of argv" src/rt/args.gir '%c16: i64 = const 16' '%c16: i64 = const 8' test-none-args
exact_mutant "no libc, Windows: a pair of surrogates one bit too low" src/rt/args.gir '%base: i32 = const 0x35fdc00' '%base: i32 = const 0x35ffc00' test-none-args
exact_mutant "no libc, Windows: memset that loses a register of its caller" src/rt/memset_x86-64-windows.s '	movzbl %dl, %edx' '	movzbl %dl, %esi; movl %esi, %edx' test-none-mem-x86-64-windows
exact_mutant "no libc, Windows: memcpy that stops a round early" src/rt/memcpy_x86-64-windows.s 'leaq -64(%r9), %r8' 'leaq -128(%r9), %r8' test-none-mem-x86-64-windows
exact_mutant "no libc, Windows: results written to the wrong handle" src/rt/floor_x86-64-windows.s 'subl $10, %ecx' 'subl $9, %ecx' test-rt-x86-64-windows
exact_mutant "no libc, Windows: a function kernel32.dll does not have" src/o_import.c '"GetTickCount64"' '"GetTickCount63"' test-win-crt

exact_mutant "Windows: no room for the callee below the stack arguments" src/l_x64.c '.shared = true, .shadow = 32,' '.shared = true, .shadow = 0,' test-win-c
exact_mutant "Windows: floats and integers counted apart" src/l_x64.c '.shared = true, .shadow = 32,' '.shared = false, .shadow = 32,' test-win-c
exact_mutant "Windows: a struct of 4 bytes passed by its address" src/l_x64.c 'z != 2 && z != 4 && z != 8' 'z != 2 && z != 8' test-win-c
exact_mutant "Windows: a struct of 3 bytes passed in a register" src/l_x64.c 'z != 2 && z != 4 && z != 8' 'z != 2 && z > 4 && z != 8' test-win-c
exact_mutant "Windows: the caller's own struct passed, not a copy" src/l_x64.c '    ap->copy = newreg(x, 8, M_RC_INT);' '    if (ap->byval) return (ap->copy = p) != M_NONE;
    ap->copy = newreg(x, 8, M_RC_INT);' test-win-c
exact_mutant "Windows: an i128 given to C in rax and rdx" src/l_x64.c 'if (x->is_cabi && cv(x)->by_ref && n == 1' 'if (false && x->is_cabi && cv(x)->by_ref && n == 1' test-win-c
exact_mutant "Windows: the 8 bytes below the saved registers not told to the unwinder" src/l_x64_frame.c 'cfi(x, b, M_CFI_SEH_ALLOC, x->pad, 0);' ';' test-win-unwind
exact_mutant "Windows: functions of the C library asked for by number" src/o_import.c 'o = le(o, 1u << 2, 2);' 'o = le(o, 0, 2);' test-win-own
exact_mutant "Windows: parts of a DLL under a name GNU ld does not order" src/o_import.c 'member ".dll", u_##x' 'member, u_##x' test-win-crt
exact_mutant "Windows: --libc msvcrt.dll forgotten" src/lowend_main.c '    if (old || none) libc = nullptr;' '    if (old || none) libc = nullptr, old = false;' test-win-crt
exact_mutant "Windows: the start of the Universal CRT with msvcrt.dll's library" src/lowend_main.c 'old = !o_tool_libc_has(libc, "_configure_narrow_argv");' 'old = false;' test-win-c
exact_mutant "Windows: snprintf that says -1 when it does not fit" src/rt/stdio_x86-64-windows.s 'memory vsnprintf, __stdio_common_vsprintf, 2' 'memory vsnprintf, __stdio_common_vsprintf, 1' test-win-crt
exact_mutant "Windows: fprintf that takes its arguments one place early" src/rt/stdio_x86-64-windows.s '	leaq 24(%rsp), %r8' '	leaq 16(%rsp), %r8' test-win-crt
exact_mutant "Windows: a function looked for in the wrong DLL" src/o_import.c '    "localeconv", "setlocale",' '    "localeconv", "setlocale", "fputs",' test-win-crt
exact_mutant "Windows: GNU as for Linux taken" src/o_tool.c '|| mc->mingw != (w && end && w < end)' '|| (w && end && w > end)' test-core
exact_mutant "Windows host: backslashes before a quote left as they are" src/o_host.c 'for (slashes++; slashes; slashes--)' 'for (slashes = 1; slashes; slashes--)' test-win-host
exact_mutant "Windows host: tools given the caller's environment" src/o_host.c 'CREATE_UNICODE_ENVIRONMENT, env, nullptr' 'CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr' test-win-host
exact_mutant "Windows host: a relative entry of PATH searched" src/o_host.c "return (letter(p[0]) && p[1] == ':'" "return p[0] != ';' || (letter(p[0]) && p[1] == ':'" test-win-host
exact_mutant "Windows host: line ends of two bytes" src/o_host.c '    (void)_setmode(_fileno(stdout), _O_BINARY);' '' test-win-host

# The frame made late (src/l_late.c).
exact_mutant "late: a value left where the entry overwrites it" src/l_late.c 'if (in->op != M_OP_ARGS && (def & bit(src))) return false;' '' test-isel
exact_mutant "late: a register a bare block uses taken for another value" src/l_late.c '    uint64_t taken = named;' '    uint64_t taken = 0;
    (void)named;' test-isel
exact_mutant "late: two values in one register" src/l_late.c 'else as[c] = (uint8_t)r, taken |= bit(r);' 'else as[c] = (uint8_t)r;' test-isel
exact_mutant "late: a value not moved back where the frame is made" src/l_late.c 'if (x.bares[b] && !before(&x, f, keeps, b)) put_back(&x, m, b, later[b], as, false);' ';' test-isel
exact_mutant "late: a value not moved back before a jump" src/l_late.c '        put_back(&x, m, b, set, as, true);' '' test-isel
exact_mutant "late: a parameter told to be where it was" src/l_late.c 'l->index = as[l->index];' '(void)0;' test-isel
exact_mutant "late: a block after a framed one taken for bare" src/l_late.c 'if (s != M_NONE && !x->framed[s]) x->framed[s] = more = true;' '(void)s;' test-isel
exact_mutant "late: a call in a bare block" src/l_late.c 'x.needs[b] = x.is[b].calls || x.is[b].slots' 'x.needs[b] = x.is[b].slots' test-isel
exact_mutant "late: nothing gained and done all the same" src/l_late.c '    if (!gains || frames > MOST_FRAMES) return G_OK;' '    if (frames > MOST_FRAMES) return G_OK;' test-isel
exact_mutant "late: a call in a bare block not refused" src/l_late.c '(x.is[b].calls || x.is[b].slots || ((x.is[b].names & keeps) && !bk->makes))' '(x.is[b].slots || ((x.is[b].names & keeps) && !bk->makes))' test-x64
exact_mutant "late: a register to give back named in a bare block not refused" src/l_late.c '((x.is[b].names & keeps) && !bk->makes)' 'false' test-x64
exact_mutant "late: a bare block after a framed one not refused" src/l_late.c 'if (bk->bare && x.framed[b]) *why' 'if (false) *why' test-x64
exact_mutant "late: the copy of a trap's call not gone to" src/l_x64_frame.c 'late.twin[o->reg]) o->reg = twins[o->reg];' 'late.twin[o->reg]) o->reg += 0;' test-isel
exact_mutant "late: a trap's call with the stack off 16" src/l_x64_frame.c '            if (head == L_AT_LIGHT) light(x, at);
            else prologue(x, at);' '            (void)light;
            if (head != L_AT_LIGHT) prologue(x, at);' test-isel
exact_mutant "late: the frame after what is moved into its registers" src/l_x64_frame.c '(in->next == M_NONE || l_late_names(x->f2, in, keeps(x)))' '(in->next == M_NONE)' test-isel
exact_mutant "late: a frame taken down that was not made" src/l_x64_frame.c 'if (d && (d->flags & M_IF_RET) && !bk->bare) epilogue' 'if (d && (d->flags & M_IF_RET)) epilogue' test-isel
exact_mutant "late, aarch64: a frame taken down that was not made" src/l_a64_frame.c 'if (d && (d->flags & M_IF_RET) && !bk->bare) epilogue' 'if (d && (d->flags & M_IF_RET)) epilogue' test-isel
exact_mutant "late, aarch64: the frame after what is moved into its registers" src/l_a64_frame.c '(in->next == M_NONE || l_late_names(x->f2, in, KEEPS))' '(in->next == M_NONE)' test-isel
exact_mutant "late: the unwinder not told a block has no frame" src/l_asm.c 'const knows want = m_func_block(f, b)->bare ? KNOWS_BARE : KNOWS_BODY;' 'const knows want = KNOWS_BODY;' test-isel
exact_mutant "late: the unwinder not told a block has a frame" src/l_asm.c '            put_knows(w, f, now, want);' '            if (want == KNOWS_BARE) put_knows(w, f, now, want);' test-isel

# What lowend writes may not depend on the compiler that built it.
fresh; sed -i 's#uint32_t kh = kreg(x, 8, c->hi);#//#; s#bind2(x, res, kreg(x, 8, c->lo), kh);#bind2(x, res, kreg(x, 8, c->lo), kreg(x, 8, c->hi));#' "$tmp/t/src/l_x64.c"
grep -qF -e 'c->lo), kreg(x, 8, c->hi));' "$tmp/t/src/l_x64.c" || { echo 'mutants: FAIL  order mutant did not apply'; fail=1; }
expect_fail "two arguments that each make an instruction" test-core

[ -z "$apply" ] || [ $fail != 0 ] || echo "mutants: ok    those of part $part of $turn fit the source"
exit $fail
