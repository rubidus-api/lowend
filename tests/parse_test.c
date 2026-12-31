/* Tests for the `.gir` reader: round trips with the printer, error positions and recovery,
 * and broken inputs that must never crash it (every prefix of the golden text, deep
 * nesting, and 100 000 randomly mutated copies).
 *
 *   parse_test <golden>
 */
#include "g_ir.h"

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

/* Parses text; prints the module into out (when the parse succeeded) and the diagnostics into
 * diag. Both sinks live in arena a. */
static g_err parse_print(const char *text, size_t n, g_arena *a, g_memsink *out, g_memsink *diag) {
    g_memsink_init(out, a);
    g_memsink_init(diag, a);
    g_mod m;
    g_err e = g_parse_mod(&m, text, n, &diag->sink);
    if (e == G_OK) CHECK(g_print_mod(&m, &out->sink) == G_OK);
    g_mod_free(&m);
    return e;
}

static bool same(const g_memsink *s, const char *text, size_t n) {
    return s->len == n && memcmp(s->data, text, n) == 0;
}

static bool diag_has(const g_memsink *d, const char *needle) {
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= d->len; i++)
        if (memcmp(d->data + i, needle, n) == 0) return true;
    return false;
}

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

/* ---- round trips ------------------------------------------------------------------------ */

static void test_golden_round_trip(const char *golden, size_t n) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink out, diag;
    CHECK(parse_print(golden, n, &a, &out, &diag) == G_OK);
    CHECK(diag.len == 0);
    bool eq = same(&out, golden, n);
    CHECK(eq);
    if (!eq) fprintf(stderr, "parse_test: golden round trip differs (%zu vs %zu bytes)\n", out.len, n);
    g_arena_free(&a);
}

static const char edges[] =
    "gir 1 ptrbits=32\n"
    "trap 7 \"say \\\"hi\\\"\\x0a\" exit=-1\n"
    "file 0 \"\xed\x95\x9c.low\"\n"
    "extern @\"odd name\"() -> () conv=3\n"
    "extern @narrow(i8 sext, i64, i16 zext, i1 zext, st) -> (i8 zext, i16 sext, st)\n"
    "data @tbl x\"01ab\" align=4\n"
    "\n"
    "func @e(%0: ptr, $1) -> (st) export {\n"
    "  %2: i128 = const 0x00000000000000010000000000000005\n"
    "  %3: i32 = const 8\n"
    "  %4: i8 = const 0\n"
    "  !0:7\n"
    "  %5: i64 = const -1\n"
    "  !-\n"
    "  %6: i64 = const 0x00000000000186a0\n"
    "  %7: f32 = const 0x1.8p+0\n"
    "  %8: f64 = const -0x0.0000000000001p-1022\n"
    "  %9: f64 = const nan:0x1\n"
    "  %10: f64 = const -inf\n"
    "  $11 = memcpy %0, %0, %3, $1\n"
    "  $12 = memset %0, %4, %3, $11\n"
    "  %13: i32, $14 = load %0, $12 align=4 volatile\n"
    "  %15: i32, $16 = aload.acquire %0, $14\n"
    "  $17 = astore.release %0, %15, $16\n"
    "  %18: i1 = icmp.ne %15, %13\n"
    "  %19: i32, $20 = switch %18 {\n"
    "    case 0x0000000000010000 {\n"
    "      yield %13, $17\n"
    "    }\n"
    "    case -1 {\n"
    "      exit 1, %15, $17\n"
    "    }\n"
    "    default {\n"
    "      %21: i32, $22 = block {\n"
    "        exit 2, %13, $17\n"
    "      }\n"
    "      yield %21, $22\n"
    "    }\n"
    "  }\n"
    "  return $20\n"
    "}\n";

/* Hand-written: free names and file numbers, comments, blank lines, \r\n, integers in any
 * spelling, a trap declared after its use and a call to a function defined later. */
static const char hand[] =
    "; a comment line\r\n"
    "gir 1 ptrbits=64\n"
    "file 9 \"main.low\"\n"
    "\n"
    "func @main(%n: i64, $s) -> (i64, st) {   ; trailing comment\n"
    "  %r: i64, $s2 = call @later(%n, $s) !9:4\n"
    "  %big: i64 = const 0xffffffffffffffff\n"
    "  %sum: i64, %ovf: i1 = addo.u %r, %big\n"
    "  $s3 = trapif %ovf, $s2 code=0x9\n"
    "  %out: i64, $s4 = loop (%i: i64 = %r, $st0 = $s3) {\n"
    "    %done: i1 = icmp.eq %i, %big\n"
    "    if %done {\n"
    "      exit 1, %i, $st0\n"
    "    } else {\n"
    "      yield\n"
    "    }\n"
    "    %nx: i64 = add %i, %big\n"
    "    next %nx, $st0\n"
    "  }\n"
    "  return %out, $s4\n"
    "}\n"
    "\n"
    "func @later(%x: i64, $s) -> (i64, st) {\n"
    "  %h: i64 = div.u.nt %x, %x\n"
    "  %q: i32 = fcvt.s.nt %one_f\n"
    "  return %h, $s\n"
    "}\n"
    "trap 9 \"boom\" exit=3\n";

static void test_round_trips(void) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink out, diag, out2, diag2;
    CHECK(parse_print(edges, sizeof edges - 1, &a, &out, &diag) == G_OK);
    bool eq = same(&out, edges, sizeof edges - 1);
    CHECK(eq);
    if (!eq) fprintf(stderr, "parse_test: edges differ:\n%.*s%.*s", (int)out.len, out.data, (int)diag.len, diag.data);

    /* `%one_f` is undefined: the reader reports it with its position and keeps going */
    CHECK(parse_print(hand, sizeof hand - 1, &a, &out, &diag) == G_ERR_PARSE);
    CHECK(diag_has(&diag, "25:23: %one_f is not defined before this use"));

    /* without that line the text reads; printing it, reading the print and printing again
     * gives the same text (the second round is stable) */
    static char fixed[sizeof hand];
    const char *cut = strstr(hand, "  %q: i32");
    size_t pre = (size_t)(cut - hand);
    const char *after = strchr(cut, '\n') + 1;
    memcpy(fixed, hand, pre);
    memcpy(fixed + pre, after, (size_t)(hand + sizeof hand - 1 - after));
    size_t fn = pre + (size_t)(hand + sizeof hand - 1 - after);
    CHECK(parse_print(fixed, fn, &a, &out, &diag) == G_OK);
    CHECK(diag.len == 0);
    CHECK(parse_print(out.data, out.len, &a, &out2, &diag2) == G_OK);
    CHECK(out2.len == out.len && memcmp(out2.data, out.data, out.len) == 0);
    CHECK(diag_has(&out, "trap 9 \"boom\" exit=3\nfile 0 \"main.low\"\n"));
    CHECK(diag_has(&out, "  !0:4\n  %2: i64, $3 = call @later(%0, $1)\n  !-\n"));
    CHECK(diag_has(&out, "  %4: i64 = const -1\n"));
    CHECK(diag_has(&out, "  $7 = trapif %6, $3 code=9\n"));
    CHECK(diag_has(&out, "  %8: i64, $9 = loop (%10: i64 = %2, $11 = $7) {\n"));

    /* struct (with repeat > 1, overlapping union offsets, (1) omitted), byval/sret,
     * cabi, export, calli.c round-trip stably. */
    const char abi_in[] =
        "gir 1 ptrbits=64\n"
        "struct @pair { 0: i32(1), 4: f32 } size=8 align=4\n"
        "struct @vec3 { 0: f32(3) } size=12 align=4\n"
        "struct @uni { 0: i64, 0: f64 } size=8 align=8\n"
        "extern @ext_s(ptr byval @pair, i8 sext, ptr byval @uni, st) -> (i32, st)\n"
        "\n"
        "func @cb(%0: ptr sret @vec3, %1: ptr byval @pair, $2) -> (st) cabi {\n"
        "  return $2\n"
        "}\n"
        "\n"
        "func @drv(%0: ptr, %1: ptr, %2: ptr, %3: i8, %4: i1, $5) -> (i32, st) export {\n"
        "  %6: ptr = symaddr @cb\n"
        "  $7 = calli.c %6(%0 sret @vec3, %1 byval @pair, %3 sext, %4 zext, $5)\n"
        "  %8: i32, $9 = call @ext_s(%1, %3, %2, $7)\n"
        "  return %8, $9\n"
        "}\n";
    const char abi_want[] =
        "gir 1 ptrbits=64\n"
        "struct @pair { 0: i32, 4: f32 } size=8 align=4\n"
        "struct @vec3 { 0: f32(3) } size=12 align=4\n"
        "struct @uni { 0: i64, 0: f64 } size=8 align=8\n"
        "extern @ext_s(ptr byval @pair, i8 sext, ptr byval @uni, st) -> (i32, st)\n"
        "\n"
        "func @cb(%0: ptr sret @vec3, %1: ptr byval @pair, $2) -> (st) cabi {\n"
        "  return $2\n"
        "}\n"
        "\n"
        "func @drv(%0: ptr, %1: ptr, %2: ptr, %3: i8, %4: i1, $5) -> (i32, st) export {\n"
        "  %6: ptr = symaddr @cb\n"
        "  $7 = calli.c %6(%0 sret @vec3, %1 byval @pair, %3 sext, %4 zext, $5)\n"
        "  %8: i32, $9 = call @ext_s(%1, %3, %2, $7)\n"
        "  return %8, $9\n"
        "}\n";
    CHECK(parse_print(abi_in, sizeof abi_in - 1, &a, &out, &diag) == G_OK);
    CHECK(diag.len == 0 && same(&out, abi_want, sizeof abi_want - 1));
    CHECK(parse_print(out.data, out.len, &a, &out2, &diag2) == G_OK);
    CHECK(diag2.len == 0 && out2.len == out.len && memcmp(out2.data, out.data, out.len) == 0);
    g_arena_free(&a);
}

/* ---- errors ----------------------------------------------------------------------------- */

typedef struct {
    const char *text;
    const char *want; /* a line the diagnostics must contain */
} bad_case;

#define HEAD "gir 1 ptrbits=64\n"
#define FN(body) HEAD "func @f(%a: i64, %c: i1, %p: ptr, $s) -> () {\n" body "  return\n}\n"

/* A place line gives the place of what stands below it, as places at the ends of the lines do. */
static void test_place_lines(void) {
    static const char head[] = "gir 1 ptrbits=64\nfile 0 \"a.low\"\nfile 1 \"b.low\"\n\n";
    static const char ends[] =
        "func @f(%c: i1, %x: i64) -> (i64) {\n  %a: i64 = add %x, %x\n  %b: i64 = add %a, %x !0:3\n"
        "  %r: i64 = if %c !0:3 {\n    %d: i64 = add %b, %x !1:9 @g\n    yield %d !1:9 @g\n  } else {\n    yield %b !1:9 @g\n  }\n"
        "  %q: i64 = add %r, %x !1:9\n  %e: i64 = add %q, %x !0:4\n  %h: i64 = add %e, %x !0:3\n  %i: i64 = add %h, %x !0:4\n  return %i\n}\n\n"
        "func @g(%x: i64) -> (i64) {\n  %y: i64 = switch %x {\n    case 1 {\n      yield %x !0:4\n    }\n    default {\n      yield %x !0:4\n    }\n  }\n"
        "  return %y !0:5\n}\n";
    static const char held[] = /* with lines that change nothing, below an end and between arms as well */
        "func @f(%c: i1, %x: i64) -> (i64) {\n  !-\n  %a: i64 = add %x, %x\n!0:3\n  %b: i64 = add %a, %x\n"
        "  %r: i64 = if %c {\n    !1:9 @g\n    %d: i64 = add %b, %x\n    !1:9 @g\n    yield %d\n  } else {\n    yield %b\n    !0:1\n  }\n  !1:9\n"
        "  %q: i64 = add %r, %x\n  !0:4\n  %e: i64 = add %q, %x\n  %h: i64 = add %e, %x !0:3\n  %i: i64 = add %h, %x\n  !-\n  return %i\n  !0:77\n}\n\n"
        "func @g(%x: i64) -> (i64) {\n  %y: i64 = switch %x {\n    !0:4\n    case 1 {\n      yield %x\n    }\n    default {\n      yield %x\n    }\n  }\n"
        "  return %y !0:5\n}\n";
    static const char want[] =
        "func @f(%0: i1, %1: i64) -> (i64) {\n  %2: i64 = add %1, %1\n  !0:3\n  %3: i64 = add %2, %1\n"
        "  %4: i64 = if %0 {\n    !1:9 @g\n    %5: i64 = add %3, %1\n    yield %5\n  } else {\n    yield %3\n  }\n"
        "  !1:9\n  %6: i64 = add %4, %1\n  !0:4\n  %7: i64 = add %6, %1\n  !0:3\n  %8: i64 = add %7, %1\n  !0:4\n  %9: i64 = add %8, %1\n  !-\n  return %9\n}\n\n"
        "func @g(%0: i64) -> (i64) {\n  %1: i64 = switch %0 {\n    case 1 {\n      !0:4\n      yield %0\n    }\n    default {\n      yield %0\n    }\n  }\n"
        "  !0:5\n  return %1\n}\n";
    const char *const bodies[] = {ends, held, want};
    for (unsigned k = 0; k < 3; k++) {
        char text[2048];
        size_t n = (size_t)snprintf(text, sizeof text, "%s%s", head, bodies[k]);
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink out, diag;
        g_memsink_init(&out, &a);
        g_memsink_init(&diag, &a);
        CHECK(n < sizeof text && parse_print(text, n, &a, &out, &diag) == G_OK);
        CHECK(diag.len == 0);
        CHECK(out.len == sizeof head - 1 + sizeof want - 1 && memcmp(out.data, head, sizeof head - 1) == 0 &&
              memcmp(out.data + sizeof head - 1, want, sizeof want - 1) == 0);
        g_arena_free(&a);
    }
}

static void test_errors(void) {
    static const bad_case cases[] = {
        /* the header and the module items */
        {"", "1:1: expected NL or gir, found the end of the text"},
        {"gir 2 ptrbits=64\n", "1:5: unsupported version 2"},
        {"gir 1 ptrbits=16\n", "1:15: ptrbits is 32 or 64"},
        {"gir 1\n", "1:1: missing 'ptrbits=' (order: ptrbits)"},
        {"gir 1 ptrbits=64 x\n", "1:18: unknown attribute 'x'"},
        {HEAD "funk @f() -> () {\n}\n", "2:1: expected EOF or NL or data or disjoint or extern or file or func or struct or trap, found 'funk'"},
        {HEAD "trap 1 \"a\" exit=1\ntrap 1 \"b\" exit=1\n", "3:6: trap code 1 declared twice"},
        {HEAD "trap 1 \"\\x41\" exit=1\n", "2:8: write this string as \"A\""},
        {HEAD "trap 1 \"a\" exit=4294967295\n", "2:17: out of range"},
        {HEAD "trap -1 \"a\" exit=1\n", "2:6: expected a number from 0 to 4294967295"},
        {HEAD "trap 1 \"unterminated\n", "2:8: cannot read '\"unterminated'"},
        {HEAD "file 1 \"\"\nfunc @f() -> () {\n  return !1:1\n}\n", "2:8: a file name is not empty and holds no zero byte"},
        {HEAD "file 1 \"a\"\nfile 1 \"b\"\n", "3:6: file 1 declared twice"},
        {HEAD "data @d x\"00\" align=3\n", "2:21: the alignment of data is a power of two"},
        {HEAD "data @d x\"0\" align=1\n", "2:9: expected BYTES, found 'x'"},
        {HEAD "extern @\"a\\x00\"() -> ()\n", "2:8: a name holds no zero byte"},
        {HEAD "extern @e() -> () conv=256\n", "2:24: out of range"},
        {HEAD "extern @e(i8 signext) -> ()\n", "2:14: a parameter modifier is sext, zext, byval or sret"},
        {HEAD "extern @e(i64) -> (i8 wide)\n", "2:23: an extension is sext or zext"},
        {HEAD "extern @e(i8 sext zext) -> ()\n", "2:19: expected ) or , or SYM, found 'zext'"},
        {HEAD "extern @e(i8 \"s\") -> ()\n", "2:14: expected ) or , or WORD, found '\"s\"'"},
        {HEAD "extern @e(sext) -> ()\n", "2:11: expected ) or TYPE, found 'sext'"},
        {HEAD "func @f(%0: i8 sext) -> () {\n  return\n}\n", "2:16: a function parameter takes byval or sret, not sext"},
        {HEAD "func @f() -> (i8 zext) {\n  return\n}\n", "2:18: expected ) or ,, found 'zext'"},
        {HEAD "extern @e() -> ()\nextern @e() -> ()\n", "3:8: @e declared twice"},
        {HEAD "func @f() -> () {\n  return\n}\nfunc @f() -> () {\n  return\n}\n", "5:6: @f declared twice"},
        {HEAD "func @f() -> () cold {\n  return\n}\n", "2:17: unknown attribute 'cold'"},
        {HEAD "func @f() -> () export=1 {\n  return\n}\n", "2:24: 'export' takes no value"},
        {HEAD "func @f() -> () export export {\n  return\n}\n", "2:24: attribute 'export' is out of order or repeated (order: export cabi)"},
        {HEAD "extern @e() -> () export\n", "2:19: unknown attribute 'export'"},
        {HEAD "struct @s { 0: i32 } size=4 align=4\nextern @e(ptr byval @nope) -> ()\n", "3:21: no struct @nope"},
        {HEAD "struct @dup { 0: i32 } size=4 align=4\ndata @dup x\"00000000\" align=4\n", "3:6: @dup declared twice"},
        {HEAD "data @dup x\"00000000\" align=4\nstruct @dup { 0: i32 } size=4 align=4\n", "3:8: @dup declared twice"},
        {HEAD "extern @e(ptr byval) -> ()\n", "2:15: 'byval' needs a struct (@name)"},
        {HEAD "struct @s { 0: i32 } size=4 align=4\nextern @e(i8 sext @s) -> ()\n", "3:19: 'sext' takes no struct name"},
        {HEAD "struct @s { 0: i32 } size=4 align=4\nextern @e() -> (ptr byval @s)\n", "3:21: a result takes sext or zext, not byval"},
        {HEAD "struct @s { 0: i32 } size=4 align=4\nextern @g(i8 sext, st) -> (st)\nfunc @f(%0: i8, $1) -> (st) {\n  $2 = call @g(%0 sext, $1)\n  return $2\n}\n",
         "5:19: argument modifiers are allowed only on calli.c"},
        {HEAD "extern @g(i8 sext, st) -> (st)\nfunc @f(%0: i8, $1) -> (st) {\n  tailcall @g(%0 sext, $1)\n}\n",
         "4:18: argument modifiers are allowed only on calli.c"},
        {HEAD "func @f(%p: ptr, %0: i8, $1) -> (st) {\n  $2 = calli %p(%0 sext, $1)\n  return $2\n}\n",
         "3:20: argument modifiers are allowed only on calli.c"},
        {HEAD "func @f(%0: i64) -> (i64) {\n  %1: i64 = add.c %0, %0\n  return %1\n}\n",
         "3:13: unexpected '.c' in 'add.c'"},
        {HEAD "struct @s { -1: i32 } size=4 align=4\n", "2:13: -1 does not fit u64"},
        {HEAD "func @f(%x: st) -> () {\n  return\n}\n", "2:13: a state value is written $name, without a type"},
        {HEAD "func @f(%x: i8, %x: i8) -> () {\n  return\n}\n", "2:17: %x is defined twice"},
        {HEAD "func @f() -> () {\n  return\n}\nfile 0 \"unused.low\"\n", "5:6: file 0 is never used (it would not survive a round trip)"},
        /* words */
        {FN("  %x: i64 = frob %a\n"), "3:13: unknown operation 'frob'"},
        {FN("  %x: i1 = icmp.less %a, %a\n"), "3:12: 'icmp' needs a predicate in its word: icmp.less.<eq|ne|slt|sle|sgt|sge|ult|ule|ugt|uge>"},
        {FN("  %x: i64, $t = armw.add %p, %a, $s\n"), "3:17: 'armw' needs a memory order in its word: armw.add.<relaxed|acquire|release|acq_rel|seq_cst>"},
        {FN("  %x: i64 = add.nt %a, %a\n"), "3:13: 'add' has no .nt form"},
        {FN("  %x: i64 = div.s.nt.nt %a, %a\n"), "3:13: unexpected '.nt' in 'div.s.nt.nt'"},
        /* operands, attributes, results */
        {FN("  %x: i64 = add %a, %b\n"), "3:21: %b is not defined before this use"},
        {FN("  %x: i64 = add %a\n"), "3:13: 'add' needs a value (%name)"},
        {FN("  %x: i64 = add %a, $s\n"), "3:21: expected a value (%name)"},
        {FN("  %x: i64 = add %a, %a, %a\n"), "3:25: too many operands for 'add'"},
        {FN("  %x: i64, $t = div.s %a, %a\n"), "3:17: 'div.s' needs the state token ($name) last"},
        {FN("  %x: i64 = div.s %a, %a, $s\n"), "3:3: 'div.s' gives the state token ($name) last"},
        {FN("  %x: i64, %y: i64 = add %a, %a\n"), "3:3: 'add' gives 1 result, the text names 2"},
        {FN("  %x: i32 = add %a, %a\n"), "3:7: result 0 of 'add' is i64, not i32"},
        {FN("  $x = add %a, %a\n"), "3:3: result 0 of 'add' is i64, not st"},
        {FN("  %x: i8, $t = load %p, $s\n"), "3:16: missing 'align=' (order: align class volatile)"},
        {FN("  %x: i8, $t = load %p, $s align\n"), "3:28: 'align' needs a value"},
        {FN("  %x: i8, $t = load %p, $s align=1 volatile=1\n"), "3:45: 'volatile' takes no value"},
        {FN("  %x: i8, $t = load %p, $s align=-1\n"), "3:34: must not be negative"},
        {FN("  %x: i8, $t = load %p, $s align=x\n"), "3:34: expected a number"},
        {FN("  %x: i8, $t = load %p, $s align=1 class=0\n"), "3:42: a class is a number from 1 to 255"},
        {FN("  %x: i8, $t = load %p, $s align=1 class=256\n"), "3:42: out of range"},
        {FN("  %x: i8, $t = load %p, $s align=1 volatile class=3\n"), "3:45: attribute 'class' is out of order or repeated (order: align class volatile)"},
        {HEAD "func @f(%0: i8) -> () {\n  fact %0 lo=0 hi=300 cert=1\n  return\n}\n", "3:19: 300 does not fit i8"},
        {HEAD "func @f(%0: i8) -> () {\n  fact %0 hi=3 lo=0 cert=1\n  return\n}\n", "3:11: attribute 'hi' is out of order (order: lo hi cert)"},
        {HEAD "func @f(%0: i8) -> () {\n  fact %0 lo=0 hi=3\n  return\n}\n", "3:3: missing 'cert=' (order: lo hi cert)"},
        {HEAD "func @f(%0: ptr) -> () {\n  fact %0 lo=0 hi=3 cert=1\n  return\n}\n", "3:3: a fact is about an integer of at most 64 bits, not ptr"},
        {HEAD "func @f(%0: i128) -> () {\n  fact %0 lo=0 hi=3 cert=1\n  return\n}\n", "3:3: a fact is about an integer of at most 64 bits, not i128"},
        {FN("  readable %p, %a cert=1\n"), "3:19: unknown attribute 'cert'"},
        {FN("  $t = swapctx %p, $s\n"), "3:20: expected a value (%name)"},
        {FN("  readable %p\n"), "3:3: 'readable' needs a value (%name)"},
        {FN("  readable %p, %a, $s\n"), "3:20: too many operands for 'readable'"},
        {FN("  $t = readable %p, %a\n"), "3:3: 'readable' gives 0 results, the text names 1"},
        {HEAD "disjoint 1 256 cert=1\n", "2:12: a class is a number from 1 to 255"},
        {HEAD "disjoint 2 1 cert=1\n", "2:10: write two different classes, the smaller one first"},
        {HEAD "disjoint 2 2 cert=1\n", "2:10: write two different classes, the smaller one first"},
        {HEAD "disjoint 1 2\n", "2:1: missing 'cert=' (order: cert)"},
        {HEAD "disjoint 1 2 cert=1\ndisjoint 1 2 cert=3\n", "3:10: this pair is stated twice"},
        {FN("  $t = trapif %c, $s code=4\n"), "3:27: no trap has code 4"},
        {FN("  %x: i64 = const 1 !3:1\n"), "3:22: no file 3"},
        {FN("  %x: i8 = const 300\n"), "3:18: 300 does not fit i8"},
        {FN("  %x: i8 = const -129\n"), "3:18: -129 does not fit i8"},
        {FN("  %x: i64 = const 0x1p+0\n"), "3:19: 0x1p+0 does not fit i64"},
        {FN("  %x: f64 = const 0x1.80p+0\n"), "3:19: write this f64 as 0x1.8p+0"},
        {FN("  %x: f64 = const 3\n"), "3:19: write this f64 as 0x1.8p+1"},
        {FN("  %x: f32 = const 0x1.000001p+0\n"), "3:19: not a f32 value"},
        {FN("  %x: ptr = const 0\n"), "3:19: a constant cannot be ptr"},
        {FN("  %x: i64 = const 12abc\n"), "3:19: cannot read '12abc'"},
        {FN("  %x: i64 = const 1.5\n"), "3:19: cannot read '1.5'"},
        {FN("  %x: ptr = symaddr @nowhere\n"), "3:21: no symbol @nowhere"},
        {HEAD "data @d x\"\" align=1\nfunc @f($s) -> () {\n  %x: i64, $t = call @d($s)\n  return\n}\n", "4:22: @d cannot be used here"},
        {FN("  %x: i64 = call @f(%a)\n"), "3:13: 'call' needs the state token ($name) last"},
        {FN("  %x: i64 = call @f($s)\n"), "3:3: 'call' gives the state token ($name) last"},
        {FN("  tailcall @f(%a)\n"), "3:3: 'tailcall' needs the state token ($name) last"},
        {FN("  exit 0, %a\n"), "3:8: exit 0 is written yield"},
        {FN("  %x: st = const 0\n"), "3:7: a state value is written $name, without a type"},
        {FN("  %a: i64 = const 0\n"), "3:3: %a is defined twice"},
        /* regions */
        {FN("  if %c {\n    yield\n  }\n"), "5:3: 'if' needs '} else {'"},
        {FN("  block {\n    yield\n  } else {\n    yield\n  }\n"), "5:5: only 'if' has an else part"},
        {FN("  if %c\n"), "3:3: 'if' needs a { } body"},
        {FN("  %x: i64 = add %a, %a {\n  }\n"), "3:24: 'add' has no body"},
        {FN("  switch %a {\n    case 1 {\n      yield\n    }\n  }\n"), "7:3: a switch ends with a default arm"},
        {FN("  switch %a {\n    default {\n      yield\n    }\n    case 1 {\n      yield\n    }\n  }\n"), "7:5: nothing may follow the default arm"},
        {FN("  switch %a {\n    %x: i64 = const 1\n  }\n"), "4:5: a switch holds only case and default arms"},
        {FN("  case 1 {\n  }\n"), "3:3: 'case' outside a switch"},
        {FN("  switch %a {\n    case 18446744073709551616 {\n      yield\n    }\n    default {\n      yield\n    }\n  }\n"), "4:10: case value out of range"},
        {HEAD "func @f() -> () {\n  return\n  return\n}\n", "4:3: nothing may follow 'return' in its region"},
        {HEAD "func @f() -> () {\n  block {\n    yield\n    %x: i64 = const 1\n  }\n  return\n}\n", "5:5: nothing may follow 'yield' in its region"},
        /* syntax */
        {HEAD "func @f(v0: i64) -> () {\n  return\n}\n", "2:9: expected ) or STATE or VALUE, found 'v0'"},
        {FN("  %x: i64 add %a, %a\n"), "3:11: expected , or =, found 'add'"},
        {FN("  %x: i64 = add %a %a\n"), "3:20: expected ! or ( or , or NL or WORD or {, found '%a'"},
        {FN("  %x: i64 = const 1 !0\n"), "3:23: expected :, found the end of the line"},
        {FN("  %x: i64 = add %a, %a #1\n"), "3:24: cannot read '#1'"},
        {HEAD "file 0 \"a\"\nfunc @f() -> () {\n  !0\n  return\n}\n", "4:5: expected :, found the end of the line"},
        {HEAD "file 0 \"a\"\nfunc @f() -> () {\n  !0:1 return\n}\n", "4:8: expected NL or SYM, found 'return'"},
        {HEAD "file 0 \"a\"\nfunc @f() -> () {\n  !0:1 @g @h\n  return\n}\n", "4:11: expected NL, found '@h'"},
        {HEAD "func @f() -> () {\n  !- 3\n  return\n}\n", "3:6: expected NL, found '3'"},
        {HEAD "func @f() -> () {\n  return !-\n}\n", "3:10: expected ! or ( or NL or NUM or STATE or SYM or VALUE or WORD or {, found '!-'"},
        {HEAD "func @f() -> () {\n  !3:1\n  return\n}\n", "3:4: no file 3"},
        {HEAD "file 0 \"a\"\nfunc @f() -> () {\n  return\n  !0:1\n}\n", "2:6: file 0 is never used (it would not survive a round trip)"},
        {HEAD "func @f() -> () {\n  return\n", "4:1: expected ! or !- or NL or STATE or VALUE or WORD or case or default or trap or }, found the end of the text"},
    };
    g_arena a;
    g_arena_init(&a, 0);
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        g_memsink out, diag;
        g_err e = parse_print(cases[k].text, strlen(cases[k].text), &a, &out, &diag);
        CHECK(e == G_ERR_PARSE);
        bool has = diag_has(&diag, cases[k].want);
        CHECK(has);
        if (!has) fprintf(stderr, "parse_test: case %zu wanted \"%s\", got:\n%.*s", k, cases[k].want, (int)diag.len, diag.data);
    }

    /* reading goes on: two broken lines in one function and one in the next, three reports;
     * a line that uses a value of a broken line fails without a report of its own */
    const char *multi =
        HEAD
        "func @f(%a: i8) -> (i8) {\n"
        "  %x: i8 = frob %a\n"
        "  %y: i8 = add %a, %nope\n"
        "  %z: i8 = add %x, %a\n"
        "  return %a\n"
        "}\n"
        "func @g() -> () {\n"
        "  %v: i8 = add %q, %r\n"
        "  return\n"
        "}\n";
    g_memsink out, diag;
    CHECK(parse_print(multi, strlen(multi), &a, &out, &diag) == G_ERR_PARSE);
    CHECK(diag_has(&diag, "3:12: unknown operation 'frob'"));
    CHECK(diag_has(&diag, "4:20: %nope is not defined before this use"));
    CHECK(!diag_has(&diag, "5:"));
    CHECK(diag_has(&diag, "9:16: %q is not defined before this use"));

    /* the order of reports: syntax of the whole text first; then declarations; then bodies,
     * which see every declaration (a call to a later function reads) */
    const char *order =
        HEAD
        "func @f() -> () {\n"
        "  %x: i8 = frob\n"
        "  return\n"
        "}\n"
        "trap 1 \"a\" exit=1\n"
        "func @g() -> () {\n"
        "  %y: i8 = add %y %y\n"
        "  return\n"
        "}\n";
    CHECK(parse_print(order, strlen(order), &a, &out, &diag) == G_ERR_PARSE);
    CHECK(diag_has(&diag, "8:19: expected ! or ( or , or NL or WORD or {, found '%y'"));
    CHECK(!diag_has(&diag, "frob"));
    const char *order2 =
        HEAD
        "func @f($s) -> (st) {\n"
        "  %x: i8 = frob\n"
        "  $t = call @later($s)\n"
        "  return $t\n"
        "}\n"
        "trap 1 \"a\" exit=1\n"
        "trap 1 \"b\" exit=1\n"
        "func @later($s) -> (st) {\n"
        "  return $s\n"
        "}\n";
    CHECK(parse_print(order2, strlen(order2), &a, &out, &diag) == G_ERR_PARSE);
    static const char want2[] = "8:6: trap code 1 declared twice\n3:12: unknown operation 'frob'\n";
    CHECK(diag.len == sizeof want2 - 1 && memcmp(diag.data, want2, diag.len) == 0);
    CHECK(!diag_has(&diag, "later"));

    /* the report stops at the limit */
    static char many[64 * 40];
    size_t len = 0;
    len += (size_t)snprintf(many + len, sizeof many - len, HEAD "func @f() -> () {\n");
    for (int k = 0; k < 60; k++) len += (size_t)snprintf(many + len, sizeof many - len, "  %%v%d: i8 = frob\n", k);
    len += (size_t)snprintf(many + len, sizeof many - len, "  return\n}\n");
    CHECK(parse_print(many, len, &a, &out, &diag) == G_ERR_PARSE);
    CHECK(diag_has(&diag, "too many errors"));
    CHECK(!diag_has(&diag, "54:"));

    /* a null diagnostics sink is fine */
    g_mod m;
    CHECK(g_parse_mod(&m, "gir", 3, nullptr) == G_ERR_PARSE);
    g_mod_free(&m);
    CHECK(g_parse_mod(nullptr, "", 0, nullptr) == G_ERR_INVALID_ARG);
    g_arena_free(&a);
}

/* ---- inputs that must not crash --------------------------------------------------------- */

static void test_prefixes(const char *golden, size_t n) {
    g_arena a;
    g_arena_init(&a, 0);
    size_t ok = 0;
    for (size_t k = 0; k <= n; k++) {
        g_memsink out, diag;
        g_err e = parse_print(golden, k, &a, &out, &diag);
        CHECK(e == G_OK || e == G_ERR_PARSE);
        ok += e == G_OK;
        if ((k & 63) == 0) { g_arena_free(&a); g_arena_init(&a, 0); }
    }
    CHECK(ok >= 1); /* the whole text, and the few cuts that end exactly after an item */
    g_arena_free(&a);
}

static void test_deep_nesting(void) {
    size_t depth = 2000, cap = depth * 40 + 128, len = 0;
    char *t = malloc(cap);
    CHECK(t != nullptr);
    if (!t) return;
    len += (size_t)snprintf(t + len, cap - len, "gir 1 ptrbits=64\nfunc @f() -> () {\n");
    for (size_t k = 0; k < depth; k++) len += (size_t)snprintf(t + len, cap - len, "block {\n");
    for (size_t k = 0; k < depth; k++) len += (size_t)snprintf(t + len, cap - len, "yield\n}\n");
    len += (size_t)snprintf(t + len, cap - len, "return\n}\n");
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink out, diag;
    CHECK(parse_print(t, len, &a, &out, &diag) == G_ERR_PARSE);
    CHECK(diag_has(&diag, "regions nested too deeply"));
    g_arena_free(&a);
    free(t);
}

static uint64_t rng(uint64_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static void test_mutations(const char *golden, size_t n, unsigned count) {
    static const char alphabet[] = "{}(),=:!%$-@\"\n ;x0123456789abcdefpvi.styield";
    char *buf = malloc(n + 64);
    CHECK(buf != nullptr);
    if (!buf) return;
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    unsigned parsed = 0;
    g_arena a;
    g_arena_init(&a, 0);
    for (unsigned it = 0; it < count; it++) {
        memcpy(buf, golden, n);
        size_t len = n;
        unsigned edits = 1 + (unsigned)(rng(&seed) % 8);
        for (unsigned e = 0; e < edits; e++) {
            size_t pos = len ? (size_t)(rng(&seed) % len) : 0;
            uint64_t r = rng(&seed);
            char c = (r & 1) ? alphabet[(r >> 8) % (sizeof alphabet - 1)] : (char)(r >> 16);
            switch (r % 3) {
            case 0: if (len) buf[pos] = c; break;                       /* replace */
            case 1: if (len) { memmove(buf + pos, buf + pos + 1, len - pos - 1); len--; } break;
            default:
                if (len < n + 63) { memmove(buf + pos + 1, buf + pos, len - pos); buf[pos] = c; len++; }
                break;
            }
        }
        g_memsink out, diag;
        g_err e = parse_print(buf, len, &a, &out, &diag);
        CHECK(e == G_OK || e == G_ERR_PARSE);
        if (e == G_OK) {
            /* what reads must print, read back and print the same */
            parsed++;
            g_memsink out2, diag2;
            CHECK(parse_print(out.data, out.len, &a, &out2, &diag2) == G_OK);
            bool stable = out2.len == out.len && memcmp(out2.data, out.data, out.len) == 0;
            CHECK(stable);
            if (!stable || diag2.len) {
                fprintf(stderr, "parse_test: unstable round trip, input:\n%.*s\nprinted:\n%.*s\ndiag:\n%.*s\n",
                        (int)len, buf, (int)out.len, out.data, (int)diag2.len, diag2.data);
                break;
            }
        }
        if ((it & 255) == 0) { g_arena_free(&a); g_arena_init(&a, 0); }
    }
    g_arena_free(&a);
    free(buf);
    printf("parse_test: %u mutated inputs, %u read without error\n", count, parsed);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: parse_test <golden>\n");
        return 2;
    }
    size_t n = 0;
    char *golden = read_file(argv[1], &n);
    CHECK(golden != nullptr);
    if (!golden) return 1;
    unsigned count = 100000;
    const char *env = getenv("LOWEND_FUZZ_COUNT");
    if (env && *env) count = (unsigned)strtoul(env, nullptr, 10);
    test_golden_round_trip(golden, n);
    test_place_lines();
    test_round_trips();
    test_errors();
    test_prefixes(golden, n);
    test_deep_nesting();
    test_mutations(golden, n, count);
    free(golden);
    printf("parse_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
