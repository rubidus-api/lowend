/* Tests for the G-IR interpreter.
 *
 *   run_test <golden>       answers of the golden examples, control flow, calls, traps,
 *                           limits, refused arguments, and mutated texts that pass the
 *                           verifier run with random arguments to a defined end
 *   run_test --op-table     reads lines "<op> <type> [<type>] <hex>..." (a conversion
 *                           names the type it converts to second; extract and insert are
 *                           written extract@LANE) and writes each with
 *                           " -> <hex>..." (or "-> trapped", "-> nt_false") after it, running
 *                           every line as .gir text through the reader, the verifier and the
 *                           interpreter; tests/op_oracle.py writes the lines and checks the
 *                           answers with its own arithmetic
 */
#include "g_entry.h"
#include "g_run.h"
#include "g_text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static int checks;

#define CHECK(cond)                                                              \
    do {                                                                         \
        checks++;                                                                \
        if (!(cond)) {                                                           \
            failures++;                                                          \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                        \
    } while (0)

static char *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return nullptr;
    char *buf = nullptr;
    size_t cap = 0, len = 0;
    for (;;) {
        if (len == cap) {
            cap = cap ? cap * 2 : 4096;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); fclose(f); return nullptr; }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, cap - len, f);
        len += got;
        if (got == 0) break;
    }
    fclose(f);
    *n = len;
    return buf;
}

static g_word W(uint64_t lo) { return (g_word){lo, 0}; }

/* A module read from text, ready to run. */
typedef struct {
    g_mod m;
    g_runner r;
    bool ok;
} prog;

static void load(prog *p, const char *text) {
    p->ok = false;
    g_err e = g_parse_mod(&p->m, text, strlen(text), nullptr);
    CHECK(e == G_OK);
    if (e != G_OK) return;
    e = g_run_init(&p->r, &p->m);
    CHECK(e == G_OK);
    p->ok = e == G_OK;
}

static void unload(prog *p) {
    if (p->ok) g_run_free(&p->r);
    g_mod_free(&p->m);
}

static g_sym sym(prog *p, const char *name) {
    g_sym s = {G_NONE};
    CHECK(g_mod_find_sym(&p->m, name, strlen(name), &s) == G_OK);
    return s;
}

/* Runs @name; returns its end and puts its results in res. */
static g_run_out call(prog *p, const char *name, const g_word *args, uint32_t nargs, g_word *res, uint32_t nres,
                      uint64_t max_steps, uint32_t max_calls) {
    g_run_out out = {.end = G_RUN_END_COUNT};
    if (!p->ok) return out;
    g_run_limits lim = {max_steps ? max_steps : 100000000, max_calls, 0}; /* a broken interpreter still stops */
    g_err ce = g_run_call(&p->r, sym(p, name), args, nargs, res, nres, &lim, &out);
    if (ce != G_OK) fprintf(stderr, "call %s: %s\n", name, g_err_name(ce));
    CHECK(ce == G_OK);
    return out;
}

/* ---- the golden examples ---------------------------------------------------------------- */

static void test_golden(const char *text) {
    prog p;
    load(&p, text);
    g_word r[2];
    g_run_out o;

    o = call(&p, "arith", nullptr, 0, r, 1, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 168);

    g_word d[] = {W(7), W(2), W(0)};
    o = call(&p, "div", d, 3, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 3);
    g_word d0[] = {W(7), W(0), W(0)};
    o = call(&p, "div", d0, 3, r, 2, 0, 0);
    CHECK(o.end == G_RUN_TRAPPED && o.trap == G_NONE && o.node != G_NONE);
    g_word dm[] = {W(1ull << 63), W(~0ull), W(0)};
    o = call(&p, "div", dm, 3, r, 2, 0, 0);
    CHECK(o.end == G_RUN_TRAPPED && o.trap == G_NONE);
    g_word dn[] = {W((uint64_t)-7), W(2), W(0)};
    o = call(&p, "div", dn, 3, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == (uint64_t)-3); /* toward zero */

    g_word h[] = {W(9)};
    o = call(&p, "half", h, 1, r, 1, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 4);

    g_word mx[] = {W((uint32_t)-5), W(3)};
    o = call(&p, "max", mx, 2, r, 1, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 3);

    static const uint64_t pin[] = {1, 2, 7, 0, 255}, pout[] = {10, 20, 30, 40, 40};
    for (unsigned k = 0; k < 5; k++) {
        g_word a = W(pin[k]);
        o = call(&p, "pick", &a, 1, r, 1, 0, 0);
        CHECK(o.end == G_RUN_RETURNED && r[0].lo == pout[k]);
    }

    for (uint64_t c = 0; c < 2; c++) {
        g_word a = W(c);
        o = call(&p, "meet", &a, 1, r, 1, 0, 0);
        CHECK(o.end == G_RUN_RETURNED && r[0].lo == (c ? 1u : 2u));
    }

    /* @sum over the host's bytes 1 .. 100; past the object, the bounds stop it */
    g_word buf = {0, 0};
    unsigned char *bytes = nullptr;
    CHECK(p.ok && g_run_alloc(&p.r, 100, 1, &buf) == G_OK && g_run_bytes(&p.r, buf, 100, &bytes) == G_OK);
    if (bytes) for (unsigned k = 0; k < 100; k++) bytes[k] = (unsigned char)(k + 1);
    g_word s0[] = {buf, W(100), W(0)};
    o = call(&p, "sum", s0, 3, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 5050);
    g_word s1[] = {buf, W(101), W(0)};
    o = call(&p, "sum", s1, 3, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_BOUNDS && o.node != G_NONE);
    g_word s2[] = {W(0x1000), W(1), W(0)}; /* an address of no object */
    o = call(&p, "sum", s2, 3, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_NO_OBJECT);
    g_word s3[] = {W(0), W(0), W(0)}; /* n = 0 never reads */
    o = call(&p, "sum", s3, 3, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0);
    g_word s4[] = {{buf.lo, buf.hi + 1000}, W(0), W(0)}; /* an object never made */
    g_run_out bad;
    CHECK(!p.ok || g_run_call(&p.r, sym(&p, "sum"), s4, 3, r, 2, nullptr, &bad) == G_ERR_INVALID_ARG);

    g_word v[] = {W(5), W(0)};
    o = call(&p, "via_slot", v, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 5);
    o = call(&p, "calls", v, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_UNSUPPORTED); /* a call to an extern */

    /* @atom: armw.add gives the old value; acas expects 0, finds 42, writes nothing */
    g_word cell = {0, 0};
    unsigned char *cb = nullptr;
    CHECK(p.ok && g_run_alloc(&p.r, 16, 8, &cell) == G_OK && g_run_bytes(&p.r, cell, 16, &cb) == G_OK);
    if (cb) cb[0] = 41;
    g_word at[] = {cell, W(0)};
    o = call(&p, "atom", at, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 41 && cb && cb[0] == 42);
    g_word at4[] = {{cell.lo + 4, cell.hi}, W(0)};
    o = call(&p, "atom", at4, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_ALIGN); /* an atomic is aligned to its size */

    /* @fl: x * 0.5, its root, at least 0.5, to i32 */
    static const struct { uint64_t in; g_run_end end; uint64_t out; } fl[] = {
        {0x4020000000000000ull, G_RUN_RETURNED, 2},  /* 8: root of 4 */
        {0x3fd0000000000000ull, G_RUN_RETURNED, 0},  /* 0.25: 0.5, cut to 0 */
        {0x4059000000000000ull, G_RUN_RETURNED, 7},  /* 100: root of 50 is 7.07 */
        {0xbff0000000000000ull, G_RUN_TRAPPED, 0},   /* -1: the root of -0.5 is NaN */
        {0x4450000000000000ull, G_RUN_TRAPPED, 0},   /* 2^70: 2^34.5 is past i32 */
    };
    for (unsigned k = 0; k < sizeof fl / sizeof fl[0]; k++) {
        g_word a2[] = {W(fl[k].in), W(0)};
        o = call(&p, "fl", a2, 2, r, 2, 0, 0);
        CHECK(o.end == fl[k].end && (o.end != G_RUN_RETURNED || r[0].lo == fl[k].out));
        CHECK(o.end != G_RUN_TRAPPED || o.trap == G_NONE); /* fcvt traps with no code */
    }

    /* @down: trap code 2 on a negative, else a tail call per step down to 0 */
    g_word dw[] = {W((uint64_t)-1), W(0)};
    o = call(&p, "down", dw, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_TRAPPED && o.trap != G_NONE && g_mod_trapinfo(&p.m, (g_trap){o.trap})->code == 2 &&
          g_mod_trapinfo(&p.m, (g_trap){o.trap})->exit_value == 102);
    g_word dw5[] = {W(1000000), W(0)};
    o = call(&p, "down", dw5, 2, r, 2, 0, 2);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0); /* tail calls do not nest */
    CHECK(p.r.fcap <= 64 && p.r.vcap <= 64);
    unload(&p);
}

/* ---- control flow, calls, traps --------------------------------------------------------- */

static const char control[] =
    "gir 1 ptrbits=64\n"
    "trap 5 \"bad\" exit=105\n"
    "\n"
    "func @swap(%0: i64) -> (i64, i64) {\n"
    "  %1: i64 = const 0\n"
    "  %2: i64 = const 1\n"
    "  %3: i64 = const 2\n"
    "  %4: i64, %5: i64 = loop (%6: i64 = %2, %7: i64 = %3, %8: i64 = %1) {\n"
    "    %9: i1 = icmp.eq %8, %0\n"
    "    if %9 {\n"
    "      exit 1, %6, %7\n"
    "    } else {\n"
    "      yield\n"
    "    }\n"
    "    %10: i64 = add %8, %2\n"
    "    next %7, %6, %10\n"
    "  }\n"
    "  return %4, %5\n"
    "}\n"
    "\n"
    "func @fact(%0: i64, $1) -> (i64, st) {\n"
    "  %2: i64 = const 1\n"
    "  %3: i1 = icmp.ule %0, %2\n"
    "  if %3 {\n"
    "    return %2, $1\n"
    "  } else {\n"
    "    yield\n"
    "  }\n"
    "  %4: i64 = sub %0, %2\n"
    "  %5: i64, $6 = call @fact(%4, $1)\n"
    "  %7: i64 = mul %0, %5\n"
    "  return %7, $6\n"
    "}\n"
    "\n"
    "func @out2(%0: i1, %1: i1) -> (i32, i32) {\n"
    "  %2: i32, %3: i32 = block {\n"
    "    %4: i32 = const 7\n"
    "    if %0 {\n"
    "      if %1 {\n"
    "        %5: i32 = const 9\n"
    "        exit 2, %5, %4\n"
    "      } else {\n"
    "        yield\n"
    "      }\n"
    "      yield\n"
    "    } else {\n"
    "      yield\n"
    "    }\n"
    "    yield %4, %4\n"
    "  }\n"
    "  return %2, %3\n"
    "}\n"
    "\n"
    "func @wide(%0: i128) -> (i32) {\n"
    "  %1: i32 = switch %0 {\n"
    "    case 0xffffffffffffffff {\n"
    "      %2: i32 = const 1\n"
    "      yield %2\n"
    "    }\n"
    "    case 0 {\n"
    "      %3: i32 = const 2\n"
    "      yield %3\n"
    "    }\n"
    "    default {\n"
    "      %4: i32 = const 3\n"
    "      yield %4\n"
    "    }\n"
    "  }\n"
    "  return %1\n"
    "}\n"
    "\n"
    "func @spin() -> () {\n"
    "  loop () {\n"
    "    next\n"
    "  }\n"
    "  return\n"
    "}\n"
    "\n"
    "func @self($0) -> (st) {\n"
    "  tailcall @self($0)\n"
    "}\n"
    "\n"
    "func @deep(%0: i64, $1) -> (i64, st) {\n"
    "  %2: i64, $3 = call @deep(%0, $1)\n"
    "  return %2, $3\n"
    "}\n"
    "\n"
    "func @one(%0: i64, $1) -> (i64, st) {\n"
    "  %2: i64 = const 1\n"
    "  %3: i64 = add %0, %2\n"
    "  return %3, $1\n"
    "}\n"
    "\n"
    "func @many(%0: i64, $1) -> (i64, st) {\n"
    "  %2: i64 = const 0\n"
    "  %3: i64, $4 = loop (%5: i64 = %2, $6 = $1) {\n"
    "    %7: i1 = icmp.eq %5, %0\n"
    "    if %7 {\n"
    "      exit 1, %5, $6\n"
    "    } else {\n"
    "      yield\n"
    "    }\n"
    "    %8: i64, $9 = call @one(%5, $6)\n"
    "    next %8, $9\n"
    "  }\n"
    "  return %3, $4\n"
    "}\n"
    "\n"
    "func @check(%0: i64, $1) -> (i64, st) {\n"
    "  %2: i64 = const 10\n"
    "  %3: i1 = icmp.ugt %0, %2\n"
    "  $4 = trapif %3, $1 code=5\n"
    "  return %0, $4\n"
    "}\n"
    "\n"
    "func @ntdiv(%0: i32, %1: i32) -> (i32) {\n"
    "  %2: i32 = div.s.nt %0, %1\n"
    "  return %2\n"
    "}\n"
    "\n"
    "func @pcmp(%0: ptr, %1: ptr) -> (i1) {\n"
    "  %2: i1 = icmp.eq %0, %1\n"
    "  return %2\n"
    "}\n"
    "\n"
    "func @cast(%0: i64) -> (i64) {\n"
    "  %1: f64 = bitcast %0\n"
    "  %2: i64 = bitcast %1\n"
    "  return %2\n"
    "}\n";

/* Nested blocks around a self-call: n levels of `block`, so each call holds n regions. */
static char *nested_recursion(unsigned n) {
    size_t cap = 256 + (size_t)n * 64;
    char *t = malloc(cap);
    if (!t) return nullptr;
    size_t len = (size_t)snprintf(t, cap, "gir 1 ptrbits=64\n\nfunc @nest(%%0: i64, $1) -> (i64, st) {\n");
    for (unsigned k = 0; k < n; k++) len += (size_t)snprintf(t + len, cap - len, "  block {\n");
    len += (size_t)snprintf(t + len, cap - len, "  %%2: i64, $3 = call @nest(%%0, $1)\n  return %%2, $3\n");
    for (unsigned k = 0; k < n; k++) len += (size_t)snprintf(t + len, cap - len, "  }\n  return %%0, $1\n");
    snprintf(t + len, cap - len, "}\n");
    return t;
}

static void test_control(void) {
    prog p;
    load(&p, control);
    g_word r[2];
    g_run_out o;

    g_word a = W(3);
    o = call(&p, "swap", &a, 1, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 2 && r[1].lo == 1); /* next swaps at once */

    g_word fa[] = {W(20), W(0)};
    o = call(&p, "fact", fa, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 2432902008176640000ull); /* n kept across the call */

    static const struct { uint64_t a, b, r0, r1; } o2[] = {{1, 1, 9, 7}, {1, 0, 7, 7}, {0, 1, 7, 7}};
    for (unsigned k = 0; k < 3; k++) {
        g_word ab[] = {W(o2[k].a), W(o2[k].b)};
        o = call(&p, "out2", ab, 2, r, 2, 0, 0);
        CHECK(o.end == G_RUN_RETURNED && r[0].lo == o2[k].r0 && r[1].lo == o2[k].r1);
    }

    /* case values are 64 bits: 2^64 - 1 matches, the same low half with high bits does not */
    g_word w[] = {{~0ull, 0}, {0, 0}, {~0ull, 1ull << 63}, {~0ull, ~0ull}, {1, 0}};
    static const uint64_t wr[] = {1, 2, 3, 3, 3};
    for (unsigned k = 0; k < 5; k++) {
        o = call(&p, "wide", &w[k], 1, r, 1, 0, 0);
        CHECK(o.end == G_RUN_RETURNED && r[0].lo == wr[k]);
    }

    o = call(&p, "spin", nullptr, 0, nullptr, 0, 100000, 0);
    uint32_t fcap = p.r.fcap, vcap = p.r.vcap;
    CHECK(o.end == G_RUN_STEPS && o.steps == 100000);
    g_word z = W(0);
    o = call(&p, "self", &z, 1, r, 1, 100000, 0);
    CHECK(o.end == G_RUN_STEPS);
    CHECK(p.r.fcap == fcap && p.r.vcap == vcap); /* the tail calls replaced their frame */

    g_word dp[] = {W(1), W(0)};
    o = call(&p, "deep", dp, 2, r, 2, 0, 5000);
    CHECK(o.end == G_RUN_CALLS && o.node != G_NONE);

    g_word mn[] = {W(1000000), W(0)};
    o = call(&p, "many", mn, 2, r, 2, 0, 2);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 1000000);

    g_word ck[] = {W(11), W(0)};
    o = call(&p, "check", ck, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_TRAPPED && g_mod_trapinfo(&p.m, (g_trap){o.trap})->code == 5 &&
          g_mod_trapinfo(&p.m, (g_trap){o.trap})->exit_value == 105);
    ck[0] = W(10);
    o = call(&p, "check", ck, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 10);

    g_word nd[] = {W(5), W(0)};
    o = call(&p, "ntdiv", nd, 2, r, 1, 0, 0);
    CHECK(o.end == G_RUN_NT_FALSE && o.node != G_NONE);
    g_word nm[] = {W(0x80000000u), W(0xffffffffu)};
    o = call(&p, "ntdiv", nm, 2, r, 1, 0, 0);
    CHECK(o.end == G_RUN_NT_FALSE);

    g_word pc[] = {W(8), W(8)}; /* pointers of no object compare by address */
    o = call(&p, "pcmp", pc, 2, r, 1, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 1);

    a = W(0x400921fb54442d18ull);
    o = call(&p, "cast", &a, 1, r, 1, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0x400921fb54442d18ull);

    /* refused calls: bits above the width, wrong counts, not a function */
    if (p.ok) {
        g_run_out out;
        g_word big = W(2);
        g_word i1s[] = {big, W(0)};
        CHECK(g_run_call(&p.r, sym(&p, "out2"), i1s, 2, r, 2, nullptr, &out) == G_ERR_INVALID_ARG);
        CHECK(g_run_call(&p.r, sym(&p, "one"), i1s, 1, r, 2, nullptr, &out) == G_ERR_INVALID_ARG);
        CHECK(g_run_call(&p.r, sym(&p, "one"), i1s, 2, r, 1, nullptr, &out) == G_ERR_INVALID_ARG);
        CHECK(g_run_call(&p.r, (g_sym){999}, i1s, 1, r, 1, nullptr, &out) == G_ERR_INVALID_ARG);
    }
    unload(&p);

    /* nesting inside each call uses the interpreter's stacks, not the C stack */
    char *t = nested_recursion(G_MAX_DEPTH - 1);
    CHECK(t != nullptr);
    if (t) {
        prog q;
        load(&q, t);
        g_word ns[] = {W(1), W(0)};
        o = call(&q, "nest", ns, 2, r, 2, 0, 20000);
        CHECK(o.end == G_RUN_CALLS);
        unload(&q);
        free(t);
    }

    /* a fresh runner whose first call has no values at all; the default call limit */
    {
        prog q;
        load(&q, "gir 1 ptrbits=64\n\nfunc @nothing() -> () {\n  return\n}\n\n"
                 "func @deep($0) -> (st) {\n  $1 = call @deep($0)\n  return $1\n}\n");
        o = call(&q, "nothing", nullptr, 0, nullptr, 0, 0, 0);
        CHECK(o.end == G_RUN_RETURNED && o.steps == 1);
        if (q.ok) {
            g_run_out out;
            g_word z0 = W(0);
            CHECK(g_run_call(&q.r, sym(&q, "deep"), &z0, 1, r, 1, nullptr, &out) == G_OK);
            CHECK(out.end == G_RUN_CALLS);
        }
        unload(&q);
    }

    /* a module that breaks a rule is not run */
    static const char broken[] = "gir 1 ptrbits=64\n\nfunc @f(%0: i64, %1: i32) -> (i64) {\n"
                                 "  %2: i64 = add %0, %1\n  return %2\n}\n";
    g_mod m;
    if (g_parse_mod(&m, broken, strlen(broken), nullptr) == G_OK) {
        g_runner rr;
        CHECK(g_run_init(&rr, &m) == G_ERR_VERIFY);
    } else {
        CHECK(false);
    }
    g_mod_free(&m);
}

/* ---- memory ----------------------------------------------------------------------------- */

static const char memtext1[] =
    "gir 1 ptrbits=64\n"
    "data @g x\"2a00000000000000\" align=8\n"
    "\n"
    "func @rd(%i: i64, $s) -> (i64, st) {\n" /* an i64 at byte i of a slot of 8 */
    "  %p: ptr, $a = slot $s size=8 align=8\n"
    "  %q: ptr = ptradd %p, %i\n"
    "  %v: i64, $b = load %q, $a align=1\n"
    "  return %v, $b\n"
    "}\n"
    "\n"
    "func @wr(%i: i64, $s) -> (i64, st) {\n"
    "  %p: ptr, $a = slot $s size=8 align=8\n"
    "  %q: ptr = ptradd %p, %i\n"
    "  %c: i64 = const 7\n"
    "  $b = store %q, %c, $a align=1\n"
    "  %v: i64, $d = load %p, $b align=8\n"
    "  return %v, $d\n"
    "}\n"
    "\n"
    "func @al(%i: i64, $s) -> (i64, st) {\n"
    "  %p: ptr, $a = slot $s size=16 align=8\n"
    "  %q: ptr = ptradd %p, %i\n"
    "  %v: i64, $b = load %q, $a align=8\n"
    "  return %v, $b\n"
    "}\n"
    "\n"
    "func @mk($s) -> (ptr, st) {\n"
    "  %p: ptr, $a = slot $s size=8 align=8\n"
    "  %c: i64 = const 5\n"
    "  $b = store %p, %c, $a align=8\n"
    "  return %p, $b\n"
    "}\n"
    "\n"
    "func @dang($s) -> (i64, st) {\n" /* a slot of a call that returned */
    "  %p: ptr, $a = call @mk($s)\n"
    "  %v: i64, $b = load %p, $a align=8\n"
    "  return %v, $b\n"
    "}\n"
    "\n"
    "func @ovl(%i: i64, %n: i64, $s) -> (i64, st) {\n" /* memcpy n bytes from p to p + i */
    "  %p: ptr, $a = slot $s size=32 align=8\n"
    "  %c: i64 = const 0x0102030405060708\n"
    "  $b = store %p, %c, $a align=8\n"
    "  %q: ptr = ptradd %p, %i\n"
    "  $d = memcpy %q, %p, %n, $b\n"
    "  %v: i64, $e = load %q, $d align=1\n"
    "  return %v, $e\n"
    "}\n"
    "\n"
    "func @zero($s) -> (i64, st) {\n" /* 4 bytes written, 8 read */
    "  %p: ptr, $a = slot $s size=16 align=8\n"
    "  %c: i32 = const 0x11223344\n"
    "  $b = store %p, %c, $a align=4\n"
    "  %v: i64, $d = load %p, $b align=8\n"
    "  return %v, $d\n"
    "}\n"
    "\n"
    "func @zloop(%n: i64, $s) -> (i64, st) {\n" /* a slot made and read unwritten each time round */
    "  %0: i64 = const 0\n"
    "  %1: i64 = const 1\n"
    "  %r: i64, $e = loop (%i: i64 = %0, %acc: i64 = %0, $t = $s) {\n"
    "    %done: i1 = icmp.uge %i, %n\n"
    "    if %done {\n"
    "      exit 1, %acc, $t\n"
    "    } else {\n"
    "      yield\n"
    "    }\n"
    "    %p: ptr, $a = slot $t size=8 align=8\n"
    "    %v: i64, $b = load %p, $a align=8\n"
    "    %acc2: i64 = add %acc, %v\n"
    "    %i2: i64 = add %i, %1\n"
    "    $c = store %p, %i2, $b align=8\n"
    "    next %i2, %acc2, $c\n"
    "  }\n"
    "  return %r, $e\n"
    "}\n"
    "\n"
    "func @zloop2(%n: i64, $s) -> (i64, st) {\n" /* two slots each round */
    "  %0: i64 = const 0\n"
    "  %1: i64 = const 1\n"
    "  %r: i64, $e = loop (%i: i64 = %0, $t = $s) {\n"
    "    %done: i1 = icmp.uge %i, %n\n"
    "    if %done {\n"
    "      exit 1, %i, $t\n"
    "    } else {\n"
    "      yield\n"
    "    }\n"
    "    %p: ptr, $a = slot $t size=8 align=8\n"
    "    %q: ptr, $b = slot $a size=24 align=8\n"
    "    $c = store %q, %i, $b align=8\n"
    "    %i2: i64 = add %i, %1\n"
    "    next %i2, $c\n"
    "  }\n"
    "  return %r, $e\n"
    "}\n"
    "\n"
    "func @stale(%n: i64, $s) -> (i64, st) {\n" /* reads the slot of the round before */
    "  %0: i64 = const 0\n"
    "  %1: i64 = const 1\n"
    "  %o: ptr, $a = slot $s size=8 align=8\n"
    "  %r: i64, $e = loop (%i: i64 = %0, %prev: ptr = %o, $t = $a) {\n"
    "    %done: i1 = icmp.uge %i, %n\n"
    "    if %done {\n"
    "      exit 1, %i, $t\n"
    "    } else {\n"
    "      yield\n"
    "    }\n"
    "    %q: ptr, $b = slot $t size=8 align=8\n"
    "    %v: i64, $c = load %prev, $b align=8\n"
    "    %i2: i64 = add %i, %1\n"
    "    next %i2, %q, $c\n"
    "  }\n"
    "  return %r, $e\n"
    "}\n"
    "\n"
    "func @pm($s) -> (i64, i64, st) {\n" /* a ptr through memory, then as an integer and back */
    "  %a: ptr, $1 = slot $s size=8 align=8\n"
    "  %b: ptr, $2 = slot $1 size=8 align=8\n"
    "  %9: i64 = const 9\n"
    "  $3 = store %b, %9, $2 align=8\n"
    "  $4 = store %a, %b, $3 align=8\n"
    "  %c: ptr, $5 = load %a, $4 align=8\n"
    "  %x: i64, $6 = load %c, $5 align=8\n"
    "  %n: i64, $7 = load %a, $6 align=8\n"
    "  $8 = store %a, %n, $7 align=8\n"
    "  %d: ptr, $10 = load %a, $8 align=8\n"
    "  %y: i64, $11 = load %d, $10 align=8\n"
    "  return %x, %y, $11\n"
    "}\n"
    "\n"
    "func @cmp($s) -> (i1, i1, i1, st) {\n"
    "  %a: ptr, $1 = slot $s size=8 align=8\n"
    "  %b: ptr, $2 = slot $1 size=8 align=8\n"
    "  %0: i64 = const 0\n"
    "  %8: i64 = const 8\n"
    "  %a0: ptr = ptradd %a, %0\n"
    "  %a8: ptr = ptradd %a, %8\n"
    "  %x: i1 = icmp.eq %a, %a0\n"
    "  %y: i1 = icmp.ult %a, %a8\n"
    "  %z: i1 = icmp.eq %a8, %b\n"
    "  return %x, %y, %z, $2\n"
    "}\n"
    "\n";

static const char memtext2[] =
    "func @inc(%x: i64, $s) -> (i64, st) {\n"
    "  %1: i64 = const 1\n"
    "  %y: i64 = add %x, %1\n"
    "  return %y, $s\n"
    "}\n"
    "\n"
    "func @narrow(%x: i32, $s) -> (i32, st) {\n"
    "  return %x, $s\n"
    "}\n"
    "\n"
    "func @ci(%x: i64, %k: i8, $s) -> (i64, st) {\n" /* calli to @inc, @narrow, @g or @inc + 1 */
    "  %f: ptr = symaddr @inc\n"
    "  %w: ptr = symaddr @narrow\n"
    "  %d: ptr = symaddr @g\n"
    "  %1: i64 = const 1\n"
    "  %f1: ptr = ptradd %f, %1\n"
    "  %t: ptr = switch %k {\n"
    "  case 1 {\n"
    "    yield %w\n"
    "  }\n"
    "  case 2 {\n"
    "    yield %d\n"
    "  }\n"
    "  case 3 {\n"
    "    yield %f1\n"
    "  }\n"
    "  default {\n"
    "    yield %f\n"
    "  }\n"
    "  }\n"
    "  %r: i64, $b = calli %t(%x, $s)\n"
    "  return %r, $b\n"
    "}\n"
    "\n"
    "func @rdp(%p: ptr, $s) -> (i64, st) {\n"
    "  %v: i64, $b = load %p, $s align=8\n"
    "  return %v, $b\n"
    "}\n"
    "\n"
    "func @tc($s) -> (i64, st) {\n" /* a tail call kills the caller's slots */
    "  %p: ptr, $a = slot $s size=8 align=8\n"
    "  tailcall @rdp(%p, $a)\n"
    "}\n"
    "\n"
    "func @viacall($s) -> (i64, st) {\n" /* a plain call does not */
    "  %p: ptr, $a = slot $s size=8 align=8\n"
    "  %v: i64, $b = call @rdp(%p, $a)\n"
    "  return %v, $b\n"
    "}\n"
    "\n"
    "func @cnt($s) -> (i64, st) {\n" /* data keeps what a run wrote */
    "  %g: ptr = symaddr @g\n"
    "  %v: i64, $a = load %g, $s align=8\n"
    "  %1: i64 = const 1\n"
    "  %w: i64 = add %v, %1\n"
    "  $b = store %g, %w, $a align=8\n"
    "  return %w, $b\n"
    "}\n"
    "\n"
    "func @fnrd($s) -> (i64, st) {\n" /* a function is not memory */
    "  %f: ptr = symaddr @inc\n"
    "  %v: i64, $a = load %f, $s align=1\n"
    "  return %v, $a\n"
    "}\n"
    "\n"
    "func @big($s) -> (st) {\n"
    "  %p: ptr, $a = slot $s size=0x0000000040000000 align=8\n"
    "  return $a\n"
    "}\n"
    "\n"
    "func @copy0($s) -> (i64, st) {\n" /* memcpy from unwritten bytes counts; the copy is written */
    "  %a: ptr, $1 = slot $s size=8 align=8\n"
    "  %b: ptr, $2 = slot $1 size=8 align=8\n"
    "  %8: i64 = const 8\n"
    "  $3 = memcpy %b, %a, %8, $2\n"
    "  %v: i64, $4 = load %b, $3 align=8\n"
    "  %z: i8 = const 0\n"
    "  $5 = memset %a, %z, %8, $4\n"
    "  %w: i64, $6 = load %a, $5 align=8\n"
    "  %r: i64 = add %v, %w\n"
    "  return %r, $6\n"
    "}\n"
    "\n"
    "func @rmw(%p: ptr, $s) -> (i64, i64, i64, i64, i64, i64, st) {\n"
    "  %5: i64 = const 5\n"
    "  %2: i64 = const 2\n"
    "  %ff: i64 = const 255\n"
    "  %h: i64 = const 256\n"
    "  %1: i64 = const 1\n"
    "  %9: i64 = const 9\n"
    "  %a: i64, $a = armw.add.relaxed %p, %5, $s\n"
    "  %b: i64, $b = armw.sub.acquire %p, %2, $a\n"
    "  %c: i64, $c = armw.and.release %p, %ff, $b\n"
    "  %d: i64, $d = armw.or.acq_rel %p, %h, $c\n"
    "  %e: i64, $e = armw.xor.seq_cst %p, %1, $d\n"
    "  %f: i64, $f = armw.xchg.seq_cst %p, %9, $e\n"
    "  return %a, %b, %c, %d, %e, %f, $f\n"
    "}\n"
    "\n"
    "func @pcas($s) -> (i1, i1, i64, st) {\n" /* acas on a ptr compares addresses */
    "  %a: ptr, $1 = slot $s size=8 align=8\n"
    "  %b: ptr, $2 = slot $1 size=8 align=8\n"
    "  %7: i64 = const 7\n"
    "  $3 = astore.release %b, %7, $2\n"
    "  $4 = astore.seq_cst %a, %b, $3\n"
    "  %o: ptr, %ok: i1, $5 = acas.seq_cst %a, %b, %a, $4\n"
    "  %o2: ptr, %ok2: i1, $6 = acas.relaxed %a, %b, %b, $5\n"
    "  %c: ptr, $7 = aload.acquire %a, $6\n"
    "  %8: i64 = const 0\n"
    "  %c0: ptr = ptradd %c, %8\n"
    "  $9 = fence.seq_cst $7\n"
    "  %v: i64, $10 = aload.relaxed %o, $9\n"
    "  return %ok, %ok2, %v, $10\n"
    "}\n";

static char memtext[sizeof memtext1 + sizeof memtext2]; /* the two, joined by main */

static const char mem32[] =
    "gir 1 ptrbits=32\n"
    "\n"
    "func @p32($s) -> (i32, st) {\n"
    "  %a: ptr, $1 = slot $s size=8 align=4\n"
    "  %4: i32 = const 4\n"
    "  %b: ptr = ptradd %a, %4\n"
    "  %7: i32 = const 7\n"
    "  $2 = store %b, %7, $1 align=4\n"
    "  $3 = store %a, %b, $2 align=4\n"
    "  %c: ptr, $5 = load %a, $3 align=4\n"
    "  %v: i32, $6 = load %c, $5 align=4\n"
    "  return %v, $6\n"
    "}\n";

static void zero_total(prog *p, uint64_t *bytes, uint64_t *times) {
    uint32_t n = 0;
    const g_run_zero *z = p->ok ? g_run_zero_reads(&p->r, &n) : nullptr;
    *bytes = *times = 0;
    for (uint32_t k = 0; k < n; k++) {
        *bytes += z[k].bytes;
        *times += z[k].times;
    }
}

static void test_memory(void) {
    prog p;
    load(&p, memtext);
    g_word r[7];
    g_run_out o;
    uint64_t zb, zt, zb2, zt2;
    g_word z1[] = {W(0)}; /* the state token alone */

    /* bounds: an i64 at byte 0 of 8 is in, at 1 or -1 is not */
    g_word a[] = {W(0), W(0)};
    o = call(&p, "rd", a, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0);
    a[0] = W(1);
    o = call(&p, "rd", a, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_BOUNDS);
    a[0] = W(UINT64_MAX);
    o = call(&p, "rd", a, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_BOUNDS);
    a[0] = W(0);
    o = call(&p, "wr", a, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 7);
    a[0] = W(4);
    o = call(&p, "wr", a, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_BOUNDS);

    /* alignment as the load says */
    a[0] = W(8);
    o = call(&p, "al", a, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED);
    a[0] = W(4);
    o = call(&p, "al", a, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_ALIGN);

    /* liveness: the slot of a returned call, of the round before, of a tail-calling caller */
    o = call(&p, "dang", z1, 1, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_DEAD);
    g_word st1[] = {W(1), W(0)}, st2[] = {W(2), W(0)};
    o = call(&p, "stale", st1, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 1);
    o = call(&p, "stale", st2, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_DEAD);
    o = call(&p, "tc", z1, 1, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_DEAD);
    o = call(&p, "viacall", z1, 1, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0);

    /* memcpy: apart, touching, overlapping, empty, past the end */
    static const struct { uint64_t i, n; g_run_end end; g_run_why why; } ov[] = {
        {8, 8, G_RUN_RETURNED, G_RUN_WHY_NONE},    {16, 8, G_RUN_RETURNED, G_RUN_WHY_NONE},
        {4, 8, G_RUN_MEMORY, G_RUN_WHY_OVERLAP},  {1, 2, G_RUN_MEMORY, G_RUN_WHY_OVERLAP},
        {0, 1, G_RUN_MEMORY, G_RUN_WHY_OVERLAP},  {0, 0, G_RUN_RETURNED, G_RUN_WHY_NONE},
        {28, 8, G_RUN_MEMORY, G_RUN_WHY_BOUNDS},
    };
    for (unsigned k = 0; k < sizeof ov / sizeof ov[0]; k++) {
        g_word b[] = {W(ov[k].i), W(ov[k].n), W(0)};
        o = call(&p, "ovl", b, 3, r, 2, 0, 0);
        CHECK(o.end == ov[k].end && o.why == ov[k].why);
        if (o.end == G_RUN_RETURNED && ov[k].n == 8) CHECK(r[0].lo == 0x0102030405060708ull);
    }

    /* reads the zero fill answers: 4 bytes written, 8 read; n rounds of an unwritten slot */
    zero_total(&p, &zb, &zt);
    o = call(&p, "zero", z1, 1, r, 2, 0, 0);
    zero_total(&p, &zb2, &zt2);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0x11223344 && zb2 - zb == 4 && zt2 - zt == 1);
    g_word zl[] = {W(3), W(0)};
    o = call(&p, "zloop", zl, 2, r, 2, 0, 0);
    zero_total(&p, &zb, &zt);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0 && zb - zb2 == 24 && zt - zt2 == 3);
    o = call(&p, "copy0", z1, 1, r, 2, 0, 0);
    zero_total(&p, &zb2, &zt2);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0 && zb2 - zb == 8 && zt2 - zt == 1); /* the memcpy only */
    o = call(&p, "wr", a, 2, r, 2, 0, 0);
    zero_total(&p, &zb, &zt);
    CHECK(zb == zb2 && zt == zt2); /* written first: nothing counted */
    if (p.ok) {
        uint32_t nz;
        const g_run_zero *z = g_run_zero_reads(&p.r, &nz);
        bool named = nz > 0;
        for (uint32_t k = 0; k < nz; k++)
            named = named && g_mod_node(&p.m, (g_node){z[k].slot})->op == G_SLOT &&
                    g_mod_node(&p.m, (g_node){z[k].node})->op != G_SLOT;
        CHECK(named);
    }

    /* a loop of 100 000 rounds, each with its own slot, and as many calls with slots: the
       memory stack stays small */
    zl[0] = W(100000);
    o = call(&p, "zloop", zl, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 0); /* every round reads a fresh zero */
    CHECK(p.r.bcap <= 64 && p.r.ocap <= 64);
    o = call(&p, "zloop2", zl, 2, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 100000);
    CHECK(p.r.bcap <= 64 && p.r.ocap <= 64); /* each dead slot goes, not only the top one */

    /* pointers through memory keep their object, as integers too */
    o = call(&p, "pm", z1, 1, r, 3, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 9 && r[1].lo == 9);
    o = call(&p, "cmp", z1, 1, r, 4, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 1 && r[1].lo == 1 && r[2].lo == 0);

    /* calli: the right function, one of another type, data, an address inside a function */
    static const struct { uint64_t k; g_run_end end; } ci[] = {
        {0, G_RUN_RETURNED}, {1, G_RUN_MEMORY}, {2, G_RUN_MEMORY}, {3, G_RUN_MEMORY}};
    for (unsigned k = 0; k < 4; k++) {
        g_word c[] = {W(41), W(ci[k].k), W(0)};
        o = call(&p, "ci", c, 3, r, 2, 0, 0);
        CHECK(o.end == ci[k].end && (o.end != G_RUN_RETURNED || r[0].lo == 42) &&
              (o.end != G_RUN_MEMORY || o.why == G_RUN_WHY_CALLEE));
    }

    /* data keeps its bytes between runs; a function cannot be read */
    o = call(&p, "cnt", z1, 1, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 43);
    o = call(&p, "cnt", z1, 1, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 44);
    o = call(&p, "fnrd", z1, 1, r, 2, 0, 0);
    CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_NOT_DATA);
    g_word gp = {0, 0};
    unsigned char *gb = nullptr;
    CHECK(p.ok && g_run_symaddr(&p.r, sym(&p, "g"), &gp) == G_OK && g_run_bytes(&p.r, gp, 8, &gb) == G_OK);
    CHECK(gb && gb[0] == 44);
    CHECK(!p.ok || g_run_symaddr(&p.r, sym(&p, "inc"), &gp) != G_OK || g_run_bytes(&p.r, gp, 1, &gb) == G_ERR_INVALID_ARG);

    /* a slot past the byte limit */
    o = call(&p, "big", z1, 1, r, 1, 0, 0);
    CHECK(o.end == G_RUN_BYTES && o.node != G_NONE);

    /* atomics: each read-modify-write gives the old value */
    g_word cell = {0, 0};
    unsigned char *cb = nullptr;
    CHECK(p.ok && g_run_alloc(&p.r, 8, 8, &cell) == G_OK && g_run_bytes(&p.r, cell, 8, &cb) == G_OK);
    if (cb) cb[0] = 10;
    g_word ra[] = {cell, W(0)};
    o = call(&p, "rmw", ra, 2, r, 7, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 10 && r[1].lo == 15 && r[2].lo == 13 && r[3].lo == 13 &&
          r[4].lo == 0x10d && r[5].lo == 0x10c && cb && cb[0] == 9 && cb[1] == 0);
    o = call(&p, "pcas", z1, 1, r, 4, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 1 && r[1].lo == 0 && r[2].lo == 7);
    unload(&p);

    /* 32-bit pointers take 4 bytes */
    load(&p, mem32);
    o = call(&p, "p32", z1, 1, r, 2, 0, 0);
    CHECK(o.end == G_RUN_RETURNED && r[0].lo == 7);
    unload(&p);
}

/* ---- mutated texts ---------------------------------------------------------------------- */

static uint64_t rng(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* Mutated copies of the text that the verifier passes are run, every function with random
 * arguments, under small limits; each run must end in one of the defined ends. */

/* ---- the address layout ------------------------------------------------------------------ */

static const char layouttext[] =
    "gir 1 ptrbits=64\n"
    "data @g x\"2a00000000000000\" align=8\n"
    "data @h x\"0000000000000000\" align=8\n"
    "func @val($s) -> (i64, st) {\n" /* reads g: no address is seen */
    "  %g: ptr = symaddr @g\n"
    "  %v: i64, $a = load %g, $s align=8\n"
    "  return %v, $a\n"
    "}\n"
    "func @addr($s) -> (i64, st) {\n" /* stores the address of g and reads it back as a number */
    "  %g: ptr = symaddr @g\n"
    "  %h: ptr = symaddr @h\n"
    "  $a = store %h, %g, $s align=8\n"
    "  %v: i64, $b = load %h, $a align=8\n"
    "  return %v, $b\n"
    "}\n";

/* Two runners placed at different addresses agree unless a function looks at an address. */
/* Memory classes: 1 is stated disjoint from 2 and from 9, 2 and 9 from nothing else. A run stops at
 * the access that breaks a statement, and only there. %k picks the two places' distance. */
static void test_classes(void) {
    static const struct { const char *what, *first, *second; uint64_t k; bool stops; } t[] = {
        {"read, then a disjoint write over it", "%a: i32, $2 = load %p, $1 align=4 class=1\n", "$3 = store %q, %x, $2 align=1 class=2\n", 3, true},
        {"the write just past it", "%a: i32, $2 = load %p, $1 align=4 class=1\n", "$3 = store %q, %x, $2 align=1 class=2\n", 4, false},
        {"write, then a disjoint read", "$2 = store %p, %x, $1 align=4 class=2\n", "%a: i32, $3 = load %q, $2 align=1 class=1\n", 1, true},
        {"two disjoint writes", "$2 = store %p, %x, $1 align=4 class=1\n", "$3 = store %q, %x, $2 align=1 class=9\n", 0, true},
        {"two disjoint reads", "%a: i32, $2 = load %p, $1 align=4 class=1\n", "%b: i32, $3 = load %q, $2 align=1 class=2\n", 0, false},
        {"one class", "$2 = store %p, %x, $1 align=4 class=1\n", "$3 = store %q, %x, $2 align=1 class=1\n", 0, false},
        {"classes nothing is stated of", "$2 = store %p, %x, $1 align=4 class=2\n", "$3 = store %q, %x, $2 align=1 class=9\n", 0, false},
        {"a class no statement names", "$2 = store %p, %x, $1 align=4 class=200\n", "$3 = store %q, %x, $2 align=1 class=1\n", 0, false},
        {"no class", "$2 = store %p, %x, $1 align=4\n", "$3 = store %q, %x, $2 align=1 class=1\n", 0, false},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        char text[1024];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ndisjoint 1 2 cert=7\ndisjoint 1 9 cert=8\n"
                 "func @f(%%k: i64, $0) -> (st) {\n%%x: i32 = const 5\n%%p: ptr, $1 = slot $0 size=16 align=8\n"
                 "%%q: ptr = ptradd %%p, %%k\n%s%sreturn $3\n}\n", t[i].first, t[i].second);
        prog p;
        load(&p, text);
        g_word in[] = {W(t[i].k), W(0)}, out[2];
        for (int again = 0; again < 2; again++) { /* a new slot starts untouched */
            g_run_out o = call(&p, "f", in, 2, out, 1, 0, 0);
            bool stopped = o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_CLASS;
            if (stopped != t[i].stops) fprintf(stderr, "run_test: classes: %s\n", t[i].what);
            CHECK(stopped == t[i].stops && (stopped || o.end == G_RUN_RETURNED));
        }
        unload(&p);
    }
    /* a slot made again each round is a new object, and the one above it moves down with its marks:
     * %prev is the last round's %q, its first 4 bytes of class 1, the others of class 2 */
    prog p;
    load(&p, "gir 1 ptrbits=64\ndisjoint 1 2 cert=7\n"
             "func @f(%n: i64, %at: i64, $s) -> (st) {\n%z: i64 = const 0\n%o: i64 = const 1\n%c4: i64 = const 4\n"
             "%x: i32 = const 5\n%y: i8 = const 6\n%far: ptr, $0 = slot $s size=8 align=8\n"
             "$r = loop (%i: i64 = %z, %prev: ptr = %far, $l = $0) {\n%d: i1 = icmp.uge %i, %n\n"
             "if %d {\nexit 1, $l\n} else {\nyield\n}\n"
             "%p: ptr, $1 = slot $l size=8 align=8\n%v: ptr = ptradd %prev, %at\n$2 = store %v, %y, $1 align=1 class=2\n"
             "%q: ptr, $3 = slot $2 size=8 align=8\n%b: i64 = and %i, %o\n%e: i1 = icmp.eq %b, %z\n"
             "$4 = if %e {\n$5 = store %p, %x, $3 align=4 class=2\nyield $5\n} else {\n"
             "$6 = store %p, %x, $3 align=4 class=1\nyield $6\n}\n"
             "$7 = store %q, %x, $4 align=4 class=1\n%w: ptr = ptradd %q, %c4\n$8 = store %w, %x, $7 align=4 class=2\n"
             "%j: i64 = add %i, %o\nnext %j, %q, $8\n}\nreturn $r\n}\n");
    for (uint64_t at = 0; at < 8; at++) {
        g_word in[] = {W(2), W(at), W(0)}, out[1];
        g_run_out o = call(&p, "f", in, 3, out, 1, 0, 0);
        CHECK(at < 4 ? o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_CLASS : o.end == G_RUN_RETURNED);
    }
    unload(&p);
}

/* A run stops at a fact that is false, for every value of an i8 against ranges of every kind. */
static void test_facts(void) {
    static const int r[][2] = {{0, 9}, {-5, 5}, {5, -5}, {7, 7}, {-128, 127}, {127, -128}, {0, 255}, {200, 255}, {1, 0}};
    for (size_t i = 0; i < sizeof r / sizeof r[0]; i++) {
        char text[512];
        snprintf(text, sizeof text, "gir 1 ptrbits=64\nfunc @f(%%x: i8) -> (i8) {\nfact %%x lo=%d hi=%d cert=3\nreturn %%x\n}\n", r[i][0], r[i][1]);
        prog p;
        load(&p, text);
        for (unsigned x = 0; x < 256; x++) {
            bool in = false; /* walk the wheel from lo to hi */
            for (uint8_t v = (uint8_t)r[i][0];; v++) {
                in = in || v == x;
                if (v == (uint8_t)r[i][1]) break;
            }
            g_word a[] = {W(x)}, out[1];
            g_run_out o = call(&p, "f", a, 1, out, 1, 0, 0);
            CHECK(in ? o.end == G_RUN_RETURNED && out[0].lo == x : o.end == G_RUN_FACT);
        }
        unload(&p);
    }
    prog p; /* not reached, not looked at */
    load(&p, "gir 1 ptrbits=64\nfunc @f(%c: i1, %x: i64) -> (i64) {\nif %c {\nfact %x lo=0 hi=9 cert=3\nyield\n} else {\nyield\n}\nreturn %x\n}\n");
    g_word a[] = {W(0), W(77)}, out[1];
    CHECK(call(&p, "f", a, 2, out, 1, 0, 0).end == G_RUN_RETURNED);
    a[0] = W(1);
    CHECK(call(&p, "f", a, 2, out, 1, 0, 0).end == G_RUN_FACT);
    unload(&p);
}

/* A run stops where the bytes said to be readable are not all in one live object; of none, nothing is said. */
static void test_readable(void) {
    prog p;
    load(&p, "gir 1 ptrbits=64\n"
             "data @d x\"0102030405060708\" align=1\n"
             "func @at(%k: i64, %n: i64) -> () {\n%d: ptr = symaddr @d\n%p: ptr = ptradd %d, %k\nreadable %p, %n\nreturn\n}\n"
             "func @left($s) -> (ptr, st) {\n%q: ptr, $1 = slot $s size=8 align=8\nreturn %q, $1\n}\n"
             "func @dead(%n: i64, $s) -> (st) {\n%q: ptr, $1 = call @left($s)\nreadable %q, %n\nreturn $1\n}\n"
             "func @func(%n: i64) -> () {\n%q: ptr = symaddr @left\nreadable %q, %n\nreturn\n}\n"
             "func @slot(%n: i64, $s) -> (i8, st) {\n%q: ptr, $1 = slot $s size=8 align=8\nreadable %q, %n\n%v: i8, $2 = load %q, $1 align=1\nreturn %v, $2\n}\n");
    static const struct { int64_t k, n; g_run_why why; } at[] = {
        {0, 8, G_RUN_WHY_NONE}, {3, 5, G_RUN_WHY_NONE}, {8, 0, G_RUN_WHY_NONE}, {900, 0, G_RUN_WHY_NONE}, {0, 9, G_RUN_WHY_BOUNDS},
        {3, 6, G_RUN_WHY_BOUNDS}, {-1, 1, G_RUN_WHY_BOUNDS}, {8, 1, G_RUN_WHY_BOUNDS}, {1, -1, G_RUN_WHY_BOUNDS}, {0, INT64_MIN, G_RUN_WHY_BOUNDS}};
    for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
        g_word a[] = {W((uint64_t)at[i].k), W((uint64_t)at[i].n)};
        const g_run_out o = call(&p, "at", a, 2, nullptr, 0, 0, 0);
        CHECK(o.why == at[i].why && o.end == (at[i].why == G_RUN_WHY_NONE ? G_RUN_RETURNED : G_RUN_MEMORY));
    }
    for (uint64_t n = 0; n < 2; n++) {
        g_word a[] = {W(n), W(0)}, out[2];
        CHECK(call(&p, "dead", a, 2, out, 1, 0, 0).why == (n ? G_RUN_WHY_DEAD : G_RUN_WHY_NONE));
        CHECK(call(&p, "func", a, 1, nullptr, 0, 0, 0).why == (n ? G_RUN_WHY_NOT_DATA : G_RUN_WHY_NONE));
        a[0] = W(8 + n);
        CHECK(call(&p, "slot", a, 2, out, 2, 0, 0).why == (n ? G_RUN_WHY_BOUNDS : G_RUN_WHY_NONE));
    }
    unload(&p);
}

/* Places: what a run does with them, and where it stops. `at` is one thing done in @go after the place %p is made for a
 * task on the stack %t; the task gives back what it got, one more each time. */
static void test_contexts(void) {
    static const struct { const char *what, *at; g_run_why why; uint64_t gives; } t[] = {
        {"asked twice", "$a = swapctx %m, %p, $n\n$z = swapctx %m, %p, $a\n", G_RUN_WHY_NONE, 2},
        {"not at all", "$z = swapctx %m, %m, $n\n", G_RUN_WHY_NONE, 0},
        {"never kept", "$z = swapctx %m, %u, $n\n", G_RUN_WHY_PLACE, 0},
        {"gone on from already", "$a = swapctx %m, %p, $n\n$b = memcpy %u, %p, %k64, $a\n$c = swapctx %m, %p, $b\n$d = memcpy %p, %u, %k64, $c\n$z = swapctx %m, %p, $d\n", G_RUN_WHY_PLACE, 0},
        {"back to where one was", "$a = swapctx %m, %p, $n\n$z = swapctx %u, %m, $a\n", G_RUN_WHY_PLACE, 0},
        {"copied elsewhere", "$a = memcpy %u, %p, %k64, $n\n$z = swapctx %m, %u, $a\n", G_RUN_WHY_PLACE, 0},
        {"left and made again", "$a = swapctx %m, %p, $n\n$b = newctx %p, %t, %size, %fn, %m, $a\n$z = swapctx %m, %p, $b\n", G_RUN_WHY_NONE, 2},
        {"its stack given to another", "$a = newctx %u, %t2, %k1024, %fn, %m, $n\n$z = swapctx %m, %p, $a\n", G_RUN_WHY_PLACE, 0},
        {"the other goes on", "$a = newctx %u, %t2, %k1024, %fn, %m, $n\n$z = swapctx %m, %u, $a\n", G_RUN_WHY_NONE, 1},
        {"a small stack", "$z = newctx %u, %t2, %k64, %fn, %m, $n\n", G_RUN_WHY_STACK, 0},
        {"more than the stack's bytes", "$z = newctx %u, %t2, %size, %fn, %m, $n\n", G_RUN_WHY_BOUNDS, 0},
        {"a place in its own stack", "$z = newctx %t, %t, %size, %fn, %m, $n\n", G_RUN_WHY_OVERLAP, 0},
        {"places half on each other", "%m16: ptr = ptradd %m, %k16\n$z = swapctx %m16, %m, $n\n", G_RUN_WHY_OVERLAP, 0},
        {"a place off sixteen", "%m8: ptr = ptradd %m, %k8\n$z = swapctx %m8, %p, $n\n", G_RUN_WHY_ALIGN, 0},
        {"a place that is short", "%m80: ptr = ptradd %m, %k80\n$z = swapctx %m80, %p, $n\n", G_RUN_WHY_BOUNDS, 0},
        {"starts at no function", "$z = newctx %u, %t, %size, %t, %m, $n\n", G_RUN_WHY_START, 0},
        {"starts at one that is not cabi", "%g: ptr = symaddr @plain\n$z = newctx %u, %t, %size, %g, %m, $n\n", G_RUN_WHY_START, 0},
        {"starts at one of another type", "%g: ptr = symaddr @other\n$z = newctx %u, %t, %size, %g, %m, $n\n", G_RUN_WHY_START, 0},
        {"the first function returns", "%g: ptr = symaddr @ends\n$a = newctx %u, %t, %size, %g, %m, $n\n$z = swapctx %m, %u, $a\n", G_RUN_WHY_ENDED, 0},
        {"the stack it stands on made anew", "%g: ptr = symaddr @anew\n$a = newctx %p, %t, %size, %g, %m, $n\n$z = swapctx %m, %p, $a\n", G_RUN_WHY_STACK, 0},
        {"the stack was a slot of what returned", "$a = call @lent(%p, %m, $n)\n$z = swapctx %m, %p, $a\n", G_RUN_WHY_PLACE, 0},
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[4096];
        const int len = snprintf(text, sizeof text, "gir 1 ptrbits=64\n"
            "func @plain(%%m: ptr, $s) -> (st) {\nreturn $s\n}\nfunc @other(%%m: ptr, %%n: i64, $s) -> (st) cabi {\nreturn $s\n}\nfunc @ends(%%m: ptr, $s) -> (st) cabi {\nreturn $s\n}\n"
            "func @anew(%%m: ptr, $s) -> (st) cabi {\n%%k: i64 = const 192\n%%tp: ptr = ptradd %%m, %%k\n%%t: ptr, $1 = load %%tp, $s align=8\n%%k8: i64 = const 64\n%%p: ptr = ptradd %%m, %%k8\n%%z: i64 = const 4096\n%%g: ptr = symaddr @ends\n$2 = newctx %%p, %%t, %%z, %%g, %%m, $1\nreturn $2\n}\n"
            "func @task(%%m: ptr, $s) -> (st) cabi {\n%%k64: i64 = const 64\n%%k128: i64 = const 128\n%%one: i64 = const 1\n%%p: ptr = ptradd %%m, %%k64\n%%o: ptr = ptradd %%m, %%k128\n"
            "$e = loop ($l = $s) {\n%%v: i64, $1 = load %%o, $l align=8\n%%w: i64 = add %%v, %%one\n$2 = store %%o, %%w, $1 align=8\n%%u: ptr = ptradd %%o, %%k64\n%%by: ptr, $3 = load %%p, $2 align=8\n$4 = swapctx %%p, %%m, $3\nnext $4\n}\nreturn $e\n}\n"
            "func @lent(%%p: ptr, %%m: ptr, $s) -> (st) {\n%%t: ptr, $1 = slot $s size=4096 align=16\n%%z: i64 = const 4096\n%%fn: ptr = symaddr @task\n$2 = newctx %%p, %%t, %%z, %%fn, %%m, $1\nreturn $2\n}\n"
            "func @go($s) -> (i64, st) {\n%%k8: i64 = const 8\n%%k16: i64 = const 16\n%%k64: i64 = const 64\n%%k80: i64 = const 208\n%%k128: i64 = const 128\n%%k192: i64 = const 192\n%%k1024: i64 = const 1024\n%%size: i64 = const 4096\n"
            "%%m: ptr, $1 = slot $s size=256 align=16\n%%u: ptr, $2 = slot $1 size=64 align=16\n%%t: ptr, $3 = slot $2 size=4096 align=16\n%%p: ptr = ptradd %%m, %%k64\n%%o: ptr = ptradd %%m, %%k128\n%%tp: ptr = ptradd %%m, %%k192\n"
            "$4 = store %%tp, %%t, $3 align=8\n%%t2: ptr = ptradd %%t, %%k1024\n%%fn: ptr = symaddr @task\n$n = newctx %%p, %%t, %%size, %%fn, %%m, $4\n%s%%r: i64, $r = load %%o, $z align=8\nreturn %%r, $r\n}\n", t[k].at);
        CHECK(len > 0 && (size_t)len < sizeof text);
        prog p;
        load(&p, text);
        for (int again = 0; again < 2; again++) { /* the second run finds nothing of the first */
            g_word out[2] = {W(77), W(0)};
            const g_run_out o = call(&p, "go", &(g_word){0}, 1, out, 2, 0, 0);
            const bool ok = o.why == t[k].why && o.end == (t[k].why ? G_RUN_MEMORY : G_RUN_RETURNED) && (t[k].why || out[0].lo == t[k].gives);
            if (!ok) fprintf(stderr, "run_test: contexts: %s: %s (%s), %llu\n", t[k].what, g_run_end_name(o.end), g_run_why_text(o.why), (unsigned long long)out[0].lo);
            CHECK(ok);
        }
        unload(&p);
    }
}

static void test_layout(void) {
    prog a, b;
    load(&a, layouttext);
    b.ok = false;
    CHECK(g_parse_mod(&b.m, layouttext, strlen(layouttext), nullptr) == G_OK);
    uint64_t far = 1ull << 40;
    CHECK(g_run_init_at(&b.r, &b.m, far) == G_OK);
    b.ok = true;
    g_word z1[] = {W(0)}, ra[2], rb[2];
    CHECK(call(&a, "val", z1, 1, ra, 2, 0, 0).end == G_RUN_RETURNED);
    CHECK(call(&b, "val", z1, 1, rb, 2, 0, 0).end == G_RUN_RETURNED);
    CHECK(ra[0].lo == 42 && rb[0].lo == 42);
    CHECK(call(&a, "addr", z1, 1, ra, 2, 0, 0).end == G_RUN_RETURNED);
    CHECK(call(&b, "addr", z1, 1, rb, 2, 0, 0).end == G_RUN_RETURNED);
    CHECK(ra[0].lo != rb[0].lo && rb[0].lo - ra[0].lo == far - 0x10000);
    g_word ga, gb;
    CHECK(g_run_symaddr(&a.r, sym(&a, "g"), &ga) == G_OK && g_run_symaddr(&b.r, sym(&b, "g"), &gb) == G_OK);
    CHECK(ga.lo == ra[0].lo && gb.lo == rb[0].lo);
    unload(&a);
    unload(&b);
    /* the first address must be a nonzero multiple of 2^30 below 2^62 */
    g_mod m;
    g_runner r;
    CHECK(g_parse_mod(&m, layouttext, strlen(layouttext), nullptr) == G_OK);
    CHECK(g_run_init_at(&r, &m, 12345) == G_ERR_INVALID_ARG);
    CHECK(g_run_init_at(&r, &m, 0) == G_ERR_INVALID_ARG);
    CHECK(g_run_init_at(&r, &m, 1ull << 62) == G_ERR_INVALID_ARG);
    CHECK(g_run_init_at(&r, &m, 1ull << 30) == G_OK);
    g_run_free(&r);
    g_mod_free(&m);
}

/* ---- entry functions (g_entry) --------------------------------------------------------- */

/* @mix takes and gives every kind an entry carries; @w hands its arguments to __lw_entry through
 * memory of its own (slots, so the interpreter needs no host memory) and reads the results
 * back: @w and @mix must give the same answers. */
static const char entry_base[] =
    "gir 1 ptrbits=64\n\n"
    "trap 1 \"end\" exit=1\n\n"
    "func @mix(%0: i1, %1: i8, %2: i16, %3: i128, %4: f64, %5: i32, $6) -> (i128, i1, f64, i16, i32, st) {\n"
    "  %7: i128 = zext %1\n  %8: i128 = add %3, %7\n  %9: i16 = zext %1\n  %10: i16 = sub %2, %9\n"
    "  %11: i32 = const 3\n  %12: i32 = mul %5, %11\n"
    "  return %8, %0, %4, %10, %12, $6\n}\n\n"
    "func @none($0) -> (st) {\n  return $0\n}\n\n"
    "func @pure(%0: i64, %1: i64) -> (i64) {\n  %2: i1 = icmp.slt %0, %1\n  if %2 {\n    return %0\n  } else {\n    yield\n  }\n  return %1\n}\n\n"
    "func @ends($0) -> (i64) {\n  trap $0 code=1\n}\n\n"
    "data @d x\"00\" align=1\n";

static const char entry_wrapper[] =
    "\nfunc @w(%0: i1, %1: i8, %2: i16, %3: i128, %4: f64, %5: i32, $6) -> (i128, i1, f64, i16, i32, st) {\n"
    "  %7: ptr, $8 = slot $6 size=96 align=16\n  %9: ptr, $10 = slot $8 size=80 align=16\n"
    "  %11: i8 = zext %0\n  $12 = store %7, %11, $10 align=1\n"
    "  %13: i64 = const 16\n  %14: ptr = ptradd %7, %13\n  $15 = store %14, %1, $12 align=1\n"
    "  %16: i64 = const 32\n  %17: ptr = ptradd %7, %16\n  $18 = store %17, %2, $15 align=2\n"
    "  %19: i64 = const 48\n  %20: ptr = ptradd %7, %19\n  $21 = store %20, %3, $18 align=16\n"
    "  %22: i64 = const 64\n  %23: ptr = ptradd %7, %22\n  $24 = store %23, %4, $21 align=8\n"
    "  %25: i64 = const 80\n  %26: ptr = ptradd %7, %25\n  $27 = store %26, %5, $24 align=4\n"
    "  $28 = call @__lw_entry(%7, %9, $27)\n"
    "  %29: i128, $30 = load %9, $28 align=16\n"
    "  %31: ptr = ptradd %9, %13\n  %32: i8, $33 = load %31, $30 align=1\n  %34: i1 = trunc %32\n"
    "  %35: ptr = ptradd %9, %16\n  %36: f64, $37 = load %35, $33 align=8\n"
    "  %38: ptr = ptradd %9, %19\n  %39: i16, $40 = load %38, $37 align=2\n"
    "  %41: ptr = ptradd %9, %22\n  %42: i32, $43 = load %41, $40 align=4\n"
    "  return %29, %34, %36, %39, %42, $43\n}\n";

static void test_entry(void) {
    g_mod m;
    CHECK(g_parse_mod(&m, entry_base, strlen(entry_base), nullptr) == G_OK);
    g_sym mix = {G_NONE}, none = {G_NONE}, pure = {G_NONE}, d = {G_NONE}, e = {G_NONE};
    CHECK(g_mod_find_sym(&m, "mix", 3, &mix) == G_OK && g_mod_find_sym(&m, "none", 4, &none) == G_OK &&
          g_mod_find_sym(&m, "pure", 4, &pure) == G_OK && g_mod_find_sym(&m, "d", 1, &d) == G_OK);
    /* refused, adding nothing: a state token on one side only, not a function */
    g_sym ends = {G_NONE};
    uint32_t nsyms = m.syms.len, nnodes = m.nodes.len;
    const char *why = nullptr;
    CHECK(g_mod_find_sym(&m, "ends", 4, &ends) == G_OK &&
          g_entry_add(&m, ends, "__lw_entry", "__lw_entry_sig", &e, &why) == G_OK && why && strstr(why, "takes a state token and gives none"));
    CHECK(g_entry_add(&m, d, "__lw_entry", "__lw_entry_sig", &e, &why) == G_OK && why && strstr(why, "not a function"));
    CHECK(m.syms.len == nsyms && m.nodes.len == nnodes);
    why = "(not run)";
    CHECK(g_entry_add(&m, mix, "__lw_entry", "__lw_entry_sig", &e, &why) == G_OK && why == nullptr);
    CHECK(g_entry_add(&m, none, "__lw_entry", "x", &e, &why) == G_OK && why && strstr(why, "already has"));
    CHECK(g_entry_add(&m, none, "x", "__lw_entry_sig", &e, &why) == G_OK && why && strstr(why, "already has"));
    CHECK(g_verify(&m, nullptr, nullptr) == G_OK);
    /* the description: counts, then kind and bits of each argument and each result */
    g_sym sig;
    static const unsigned char want[] = {6, 5, 0, 1, 0, 8, 0, 16, 0, 128, 1, 64, 0, 32, 0, 128, 0, 1, 1, 64, 0, 16, 0, 32};
    CHECK(g_mod_find_sym(&m, "__lw_entry_sig", 14, &sig) == G_OK && g_mod_sym(&m, sig)->nbytes == sizeof want &&
          memcmp(g_mod_sym(&m, sig)->bytes, want, sizeof want) == 0);
    /* an entry for a function of no values */
    g_sym e2;
    CHECK(g_entry_add(&m, none, "lw_entry2", "lw_entry2_sig", &e2, &why) == G_OK && why == nullptr);
    CHECK(g_verify(&m, nullptr, nullptr) == G_OK);
    /* a function without a state token is given one, which each of its returns hands back */
    g_sym e3;
    CHECK(g_entry_add(&m, pure, "lw_entry3", "lw_entry3_sig", &e3, &why) == G_OK && why == nullptr);
    CHECK(g_verify(&m, nullptr, nullptr) == G_OK);
    CHECK(g_mod_ftypeinfo(&m, (g_ftype){g_mod_sym(&m, pure)->ftype})->nparams == 3 && g_mod_sym(&m, pure)->ftype != g_mod_sym(&m, mix)->ftype);
    /* through the wrapper, the same answers as @mix itself */
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink t;
    g_memsink_init(&t, &a);
    CHECK(g_print_mod(&m, &t.sink) == G_OK);
    g_put(&t.sink, entry_wrapper);
    g_putn(&t.sink, "", 1);
    prog p;
    load(&p, t.data);
    CHECK(!p.ok || g_verify(&p.m, nullptr, nullptr) == G_OK);
    static const uint64_t cases[][7] = {
        {1, 200, 1000, 5, 0x3ff8000000000000ull, 7, 0},
        {0, 255, 3, 0xffffffffffffffffull, 0xbff0000000000000ull, 0x80000000u, 0xffffffffffffffffull},
        {1, 0, 0, 0, 0, 0xffffffffu, 1ull << 63},
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        g_word args[7] = {W(cases[k][0]), W(cases[k][1]), W(cases[k][2]), {cases[k][3], cases[k][6]}, W(cases[k][4]),
                          W(cases[k][5]), W(0)};
        g_word r1[6], r2[6];
        g_run_out o1 = call(&p, "mix", args, 7, r1, 6, 0, 0), o2 = call(&p, "w", args, 7, r2, 6, 0, 0);
        CHECK(o1.end == G_RUN_RETURNED && o2.end == G_RUN_RETURNED);
        for (unsigned j = 0; j < 5; j++) CHECK(r1[j].lo == r2[j].lo && r1[j].hi == r2[j].hi);
    }
    unload(&p);
    g_arena_free(&a);
    g_mod_free(&m);
}

static void test_mutated(const char *seed_text, unsigned count) {
    static const char alphabet[] = "{}(),=:!%$-@\n 0123456789ilnexyd.";
    size_t n = strlen(seed_text);
    char *buf = malloc(n + 64);
    CHECK(buf != nullptr);
    if (!buf) return;
    uint64_t seed = 0x5EED5EED12345678ull;
    unsigned passed = 0, runs = 0;
    unsigned ends[G_RUN_END_COUNT] = {0};
    for (unsigned it = 0; it < count; it++) {
        memcpy(buf, seed_text, n);
        size_t len = n;
        unsigned edits = 1 + (unsigned)(rng(&seed) % 3);
        for (unsigned e = 0; e < edits; e++) {
            size_t pos = len ? (size_t)(rng(&seed) % len) : 0;
            uint64_t r = rng(&seed);
            char c = alphabet[(r >> 8) % (sizeof alphabet - 1)];
            switch (r % 3) {
            case 0: if (len) buf[pos] = c; break;
            case 1: if (len) { memmove(buf + pos, buf + pos + 1, len - pos - 1); len--; } break;
            default:
                if (len < n + 63) { memmove(buf + pos + 1, buf + pos, len - pos); buf[pos] = c; len++; }
                break;
            }
        }
        g_mod m;
        if (g_parse_mod(&m, buf, len, nullptr) == G_OK) {
            g_runner r;
            if (g_run_init(&r, &m) == G_OK) {
                passed++;
                g_word host;
                if (g_run_alloc(&r, 64, 16, &host) != G_OK) host = W(0);
                for (uint32_t s = 0; s < m.syms.len; s++) {
                    const g_syminfo *si = g_mod_sym(&m, (g_sym){s});
                    if (si->kind != G_SK_FUNC) continue;
                    const g_ftypeinfo *ft = g_mod_ftypeinfo(&m, (g_ftype){si->ftype});
                    g_word args[16], res[16];
                    if (ft->nparams > 16 || ft->nres > 16) continue;
                    for (uint32_t k = 0; k < ft->nparams; k++) {
                        if (g_mod_ftype_param(&m, ft, k) == G_TY_PTR && rng(&seed) % 2) { /* into the host's object */
                            args[k] = (g_word){host.lo + rng(&seed) % 72, host.hi};
                            continue;
                        }
                        unsigned bits = g_ty_bits(g_mod_ftype_param(&m, ft, k), m.ptr_bits);
                        uint64_t lo = rng(&seed) % 4 == 0 ? rng(&seed) % 3 : rng(&seed);
                        uint64_t hi = bits > 64 ? rng(&seed) : 0;
                        if (bits < 64) lo &= bits ? (1ull << bits) - 1 : 0;
                        if (bits > 64 && bits < 128) hi &= (1ull << (bits - 64)) - 1;
                        args[k] = (g_word){lo, hi};
                    }
                    g_run_out out;
                    g_run_limits lim = {2000, 50, 1u << 20};
                    g_err e = g_run_call(&r, (g_sym){s}, args, ft->nparams, res, ft->nres, &lim, &out);
                    CHECK(e == G_OK);
                    if (e == G_OK) {
                        CHECK((unsigned)out.end < G_RUN_END_COUNT);
                        if ((unsigned)out.end < G_RUN_END_COUNT) ends[out.end]++;
                        CHECK(out.end != G_RUN_TRAPPED || out.trap == G_NONE || out.trap < m.traps.len);
                        CHECK((out.end == G_RUN_MEMORY) == (out.why != G_RUN_WHY_NONE) && (unsigned)out.why < G_RUN_WHY_COUNT);
                    }
                    runs++;
                }
                g_run_free(&r);
            }
        }
        g_mod_free(&m);
    }
    free(buf);
    printf("run_test: %u mutated texts, %u pass the verifier, %u runs:", count, passed, runs);
    for (unsigned k = 0; k < G_RUN_END_COUNT; k++) printf(" %s %u%s", g_run_end_name((g_run_end)k), ends[k],
                                                          k + 1 < G_RUN_END_COUNT ? "," : "\n");
}

/* ---- the operation table ---------------------------------------------------------------- */

static bool hex_word(const char *s, g_word *w) {
    if (s[0] != '0' || s[1] != 'x') return false;
    w->lo = w->hi = 0;
    for (s += 2; *s; s++) {
        unsigned d = *s >= '0' && *s <= '9' ? (unsigned)(*s - '0') : *s >= 'a' && *s <= 'f' ? (unsigned)(*s - 'a' + 10) : 99;
        if (d > 15) return false;
        w->hi = w->hi << 4 | w->lo >> 60;
        w->lo = w->lo << 4 | d;
    }
    return true;
}

static void put_hex(g_word w) {
    if (w.hi) printf("0x%llx%016llx", (unsigned long long)w.hi, (unsigned long long)w.lo);
    else printf("0x%llx", (unsigned long long)w.lo);
}

/* One line: builds @f around the operation, runs it, prints the answer. */
static int op_line(char *line) {
    char *tok[8];
    unsigned nt = 0;
    for (char *s = strtok(line, " \n"); s && nt < 8; s = strtok(nullptr, " \n")) tok[nt++] = s;
    if (nt < 3) return 1;
    const char *word = tok[0];
    char base[32];
    snprintf(base, sizeof base, "%s", word);
    size_t bl = strlen(base);
    bool dotnt = bl > 3 && strcmp(base + bl - 3, ".nt") == 0;
    if (dotnt) base[bl - 3] = '\0';
    char *at = strchr(base, '@'); /* extract@3: lane=3 */
    if (at) *at = '\0', bl = (size_t)(at - base);
    g_op op;
    if (strncmp(base, "vicmp.", 6) == 0) op = G_VICMP;
    else if (strncmp(base, "vfcmp.", 6) == 0) op = G_VFCMP;
    else if (strncmp(base, "icmp.", 5) == 0) op = G_ICMP;
    else if (strncmp(base, "fcmp.", 5) == 0) op = G_FCMP;
    else if (g_op_by_name(base, strlen(base), &op) != G_OK) return 1;
    g_sig sig = g_op_sig(op);
    bool conv = sig == G_SIG_EXT || sig == G_SIG_TRUNC || sig == G_SIG_FTOI || sig == G_SIG_ITOF ||
                sig == G_SIG_FRESIZE || sig == G_SIG_BITCAST;
    const char *ty = tok[1], *to = conv ? tok[2] : tok[1];
    unsigned first = conv ? 3 : 2, nv = nt - first;
    g_word v[4];
    for (unsigned k = 0; k < nv && k < 4; k++)
        if (!hex_word(tok[first + k], &v[k])) return 1;
    bool st = (g_op_flags(op) & G_OPF_STATE) && !dotnt;
    char text[1024];
    size_t n = (size_t)snprintf(text, sizeof text, "gir 1 ptrbits=64\n\nfunc @f(");
    const char *rty = sig == G_SIG_ICMP || sig == G_SIG_FCMP ? "i1" : to;
    g_ty lt = G_TY_ST;
    bool lanes = g_ty_by_name(ty, strlen(ty), &lt) == G_OK && g_ty_is_lane(lt);
    const char *mask = lanes ? g_ty_name(g_ty_lane_mask(lt)) : ty, *elem = lanes ? g_ty_name(g_ty_elem(lt)) : ty;
    if (sig == G_SIG_LICMP || sig == G_SIG_LFCMP) rty = mask;
    if (sig == G_SIG_EXTRACT) rty = elem;
    unsigned nparam = sig == G_SIG_CONST ? 0 : nv;
    for (unsigned k = 0; k < nparam; k++)
        n += (size_t)snprintf(text + n, sizeof text - n, "%s%%%u: %s", k ? ", " : "",
                              k, sig == G_SIG_SELECT && k == 0 ? "i1" : sig == G_SIG_VSEL && k == 0 ? mask
                              : (sig == G_SIG_INSERT && k == 1) || sig == G_SIG_SPLAT ? elem : ty);
    if (st) n += (size_t)snprintf(text + n, sizeof text - n, "%s$%u", nparam ? ", " : "", nparam);
    unsigned id = nparam + (st ? 1 : 0);
    n += (size_t)snprintf(text + n, sizeof text - n, ") -> (%s%s%s) {\n  %%%u: %s", rty,
                          sig == G_SIG_INT_OVF ? ", i1" : "", st ? ", st" : "", id, rty);
    if (sig == G_SIG_INT_OVF) n += (size_t)snprintf(text + n, sizeof text - n, ", %%%u: i1", id + 1);
    unsigned nres = sig == G_SIG_INT_OVF ? 2 : 1;
    if (st) n += (size_t)snprintf(text + n, sizeof text - n, ", $%u", id + nres);
    n += (size_t)snprintf(text + n, sizeof text - n, " = %.*s", (int)(at ? bl : strlen(word)), word);
    if (sig == G_SIG_CONST) {
        char num[G_TEXT_NUM_MAX];
        g_ty t;
        if (g_ty_by_name(ty, strlen(ty), &t) != G_OK) return 1;
        if (g_ty_is_float(t)) g_text_float(num, v[0].lo, g_ty_bits(t, 64));
        else g_text_int(num, v[0].lo, v[0].hi, g_ty_bits(t, 64));
        n += (size_t)snprintf(text + n, sizeof text - n, " %s", num);
    }
    for (unsigned k = 0; k < nparam; k++) n += (size_t)snprintf(text + n, sizeof text - n, "%s %%%u", k ? "," : "", k);
    if (st) n += (size_t)snprintf(text + n, sizeof text - n, "%s $%u", nparam ? "," : "", nparam);
    if (at) n += (size_t)snprintf(text + n, sizeof text - n, " lane=%s", word + bl + 1);
    n += (size_t)snprintf(text + n, sizeof text - n, "\n  return %%%u", id);
    if (sig == G_SIG_INT_OVF) n += (size_t)snprintf(text + n, sizeof text - n, ", %%%u", id + 1);
    if (st) n += (size_t)snprintf(text + n, sizeof text - n, ", $%u", id + nres);
    n += (size_t)snprintf(text + n, sizeof text - n, "\n}\n");
    if (n >= sizeof text) return 1;

    g_mod m;
    g_runner r;
    if (g_parse_mod(&m, text, n, nullptr) != G_OK || g_run_init(&r, &m) != G_OK) {
        fprintf(stderr, "run_test: cannot run:\n%s", text);
        g_mod_free(&m);
        return 1;
    }
    g_word args[5] = {0}, res[3];
    for (unsigned k = 0; k < nparam; k++) args[k] = v[k];
    g_run_out out;
    g_run_limits lim = {1000, 0, 0};
    g_err e = g_run_call(&r, (g_sym){0}, args, nparam + (st ? 1 : 0), res, nres + (st ? 1 : 0), &lim, &out);
    for (unsigned k = 0; k < nt; k++) printf("%s%s", k ? " " : "", tok[k]);
    printf(" ->");
    if (e != G_OK) printf(" error %s", g_err_name(e));
    else if (out.end == G_RUN_TRAPPED) printf(" trapped");
    else if (out.end == G_RUN_NT_FALSE) printf(" nt_false");
    else if (out.end != G_RUN_RETURNED) printf(" %s", g_run_end_name(out.end));
    else
        for (unsigned k = 0; k < nres; k++) { printf(" "); put_hex(res[k]); }
    printf("\n");
    g_run_free(&r);
    g_mod_free(&m);
    return 0;
}

static int op_table(void) {
    static char line[512];
    unsigned bad = 0;
    while (fgets(line, sizeof line, stdin)) bad += (unsigned)op_line(line);
    return bad ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--op-table") == 0) return op_table();
    if (argc != 2) {
        fprintf(stderr, "usage: run_test <golden> | run_test --op-table\n");
        return 2;
    }
    size_t n;
    char *golden = read_file(argv[1], &n);
    CHECK(golden != nullptr);
    if (golden) {
        char *z = realloc(golden, n + 1);
        if (z) { golden = z; golden[n] = '\0'; test_golden(golden); }
    }
    test_control();
    snprintf(memtext, sizeof memtext, "%s%s", memtext1, memtext2);
    test_memory();
    test_classes();
    test_facts();
    test_readable();
    test_contexts();
    test_layout();
    test_entry();
    { /* byval isolation, s = f(s) aliasing, zero-fill count, align/bounds stops, calli.c checks */
        static const char cabi_text[] =
            "gir 1 ptrbits=64\n"
            "struct @pair { 0: i64, 8: i64 } size=16 align=8\n"
            "struct @other { 0: i64, 8: i64 } size=16 align=8\n"
            "extern @ext_cb(ptr byval @pair, st) -> (st)\n"
            "func @mut(%0: ptr byval @pair, $1) -> (i64, st) cabi {\n"
            "  %2: i64, $3 = load %0, $1 align=8\n"
            "  %4: i64 = const 999\n"
            "  $5 = store %0, %4, $3 align=8\n"
            "  return %2, $5\n"
            "}\n"
            "func @swap_sret(%0: ptr sret @pair, %1: ptr byval @pair, $2) -> (st) cabi {\n"
            "  %3: i64, $4 = load %1, $2 align=8\n"
            "  %5: i64 = const 8\n"
            "  %6: ptr = ptradd %1, %5\n"
            "  %7: i64, $8 = load %6, $4 align=8\n"
            "  $9 = store %0, %7, $8 align=8\n"
            "  %10: ptr = ptradd %0, %5\n"
            "  $11 = store %10, %3, $9 align=8\n"
            "  return $11\n"
            "}\n"
            "func @plain(%0: ptr, $1) -> (i64, st) {\n"
            "  %2: i64 = const 7\n"
            "  return %2, $1\n"
            "}\n"
            "func @test_byval($0) -> (i64, i64, st) {\n"
            "  %1: ptr, $2 = slot $0 size=16 align=8\n"
            "  %3: i64 = const 42\n"
            "  $4 = store %1, %3, $2 align=8\n"
            "  %5: i64, $6 = call @mut(%1, $4)\n"
            "  %7: i64, $8 = load %1, $6 align=8\n"
            "  return %5, %7, $8\n"
            "}\n"
            "func @test_alias($0) -> (i64, i64, st) {\n"
            "  %1: ptr, $2 = slot $0 size=16 align=8\n"
            "  %3: i64 = const 11\n"
            "  %4: i64 = const 22\n"
            "  %5: i64 = const 8\n"
            "  $6 = store %1, %3, $2 align=8\n"
            "  %7: ptr = ptradd %1, %5\n"
            "  $8 = store %7, %4, $6 align=8\n"
            "  %9: ptr = symaddr @swap_sret\n"
            "  $10 = calli.c %9(%1 sret @pair, %1 byval @pair, $8)\n"
            "  %11: i64, $12 = load %1, $10 align=8\n"
            "  %13: i64, $14 = load %7, $12 align=8\n"
            "  return %11, %13, $14\n"
            "}\n"
            "func @test_align($0) -> (i64, st) {\n"
            "  %1: ptr, $2 = slot $0 size=24 align=8\n"
            "  %3: i64 = const 1\n"
            "  %4: ptr = ptradd %1, %3\n"
            "  %5: i64, $6 = call @mut(%4, $2)\n"
            "  return %5, $6\n"
            "}\n"
            "func @test_bounds($0) -> (i64, st) {\n"
            "  %1: ptr, $2 = slot $0 size=8 align=8\n"
            "  %3: i64, $4 = call @mut(%1, $2)\n"
            "  return %3, $4\n"
            "}\n"
            "func @test_calli_plain($0) -> (i64, st) {\n"
            "  %1: ptr, $2 = slot $0 size=16 align=8\n"
            "  %3: ptr = symaddr @plain\n"
            "  %4: i64, $5 = calli.c %3(%1 byval @pair, $2)\n"
            "  return %4, $5\n"
            "}\n"
            "func @test_calli_mismatch($0) -> (i64, st) {\n"
            "  %1: ptr, $2 = slot $0 size=16 align=8\n"
            "  %3: ptr = symaddr @mut\n"
            "  %4: i64, $5 = calli.c %3(%1 byval @other, $2)\n"
            "  return %4, $5\n"
            "}\n"
            "func @test_calli_ext($0) -> (st) {\n"
            "  %1: ptr, $2 = slot $0 size=16 align=8\n"
            "  %3: ptr = symaddr @ext_cb\n"
            "  $4 = calli.c %3(%1 byval @pair, $2)\n"
            "  return $4\n"
            "}\n"
            "func @test_plain_calli_cabi($0) -> (i64, st) {\n"
            "  %1: ptr, $2 = slot $0 size=16 align=8\n"
            "  %3: ptr = symaddr @mut\n"
            "  %4: i64, $5 = calli %3(%1, $2)\n"
            "  return %4, $5\n"
            "}\n";
        prog p;
        load(&p, cabi_text);
        g_word z1[] = {W(0)}, r[3];
        g_run_out o;
        o = call(&p, "test_byval", z1, 1, r, 3, 0, 0);
        CHECK(o.end == G_RUN_RETURNED && r[0].lo == 42 && r[1].lo == 42);
        CHECK(p.r.nzero == 1 && p.r.zero[0].bytes == 8); /* 8 unwritten bytes copied by byval */
        o = call(&p, "test_alias", z1, 1, r, 3, 0, 0);
        CHECK(o.end == G_RUN_RETURNED && r[0].lo == 22 && r[1].lo == 11);
        o = call(&p, "test_align", z1, 1, r, 2, 0, 0);
        CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_ALIGN);
        o = call(&p, "test_bounds", z1, 1, r, 2, 0, 0);
        CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_BOUNDS);
        o = call(&p, "test_calli_plain", z1, 1, r, 2, 0, 0);
        CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_CALLEE);
        o = call(&p, "test_calli_mismatch", z1, 1, r, 2, 0, 0);
        CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_CALLEE);
        o = call(&p, "test_calli_ext", z1, 1, r, 1, 0, 0);
        CHECK(o.end == G_RUN_UNSUPPORTED);
        o = call(&p, "test_plain_calli_cabi", z1, 1, r, 2, 0, 0);
        CHECK(o.end == G_RUN_MEMORY && o.why == G_RUN_WHY_CALLEE);
        unload(&p);
    }
    unsigned count = 5000;
    const char *env = getenv("LOWEND_FUZZ_COUNT");
    if (env && *env) count = (unsigned)strtoul(env, nullptr, 10);
    test_mutated(control, count);
    test_mutated(memtext, count);
    if (golden) test_mutated(golden, count);
    free(golden);
    printf("run_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
