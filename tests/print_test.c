/* Tests for the `.gir` printer: the same module printed twice gives the same text, the
 * twelve examples match the golden file, edge cases print exactly as expected, and a
 * failing sink is reported.
 *
 *   print_test <golden>            compare with the golden file
 *   print_test --update <golden>   rewrite the golden file (review the diff before keeping)
 */
#include "g_ir.h"
#include "ir_examples.h"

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

#define OK(expr) CHECK((expr) == G_OK)

static void print_into(const g_mod *m, g_arena *a, g_memsink *ms) {
    g_memsink_init(ms, a);
    OK(g_print_mod(m, &ms->sink));
}

/* First differing line, for a readable failure. */
static void report_diff(const char *want, size_t wn, const char *got, size_t gn) {
    size_t i = 0, line = 1;
    while (i < wn && i < gn && want[i] == got[i]) {
        if (want[i] == '\n') line++;
        i++;
    }
    size_t ws = i, gs = i;
    while (ws > 0 && want[ws - 1] != '\n') ws--;
    while (gs > 0 && got[gs - 1] != '\n') gs--;
    size_t we = i, ge = i;
    while (we < wn && want[we] != '\n') we++;
    while (ge < gn && got[ge] != '\n') ge++;
    fprintf(stderr, "print_test: golden differs at line %zu\n  want: %.*s\n  got:  %.*s\n", line,
            (int)(we - ws), want + ws, (int)(ge - gs), got + gs);
}

static int test_golden(const char *path, bool update) {
    g_arena a;
    g_arena_init(&a, 0);
    g_mod m1, m2;
    ir_examples_build(&m1);
    ir_examples_build(&m2);
    g_memsink s1, s2;
    print_into(&m1, &a, &s1);
    print_into(&m2, &a, &s2);
    CHECK(s1.len > 0 && s1.len == s2.len && memcmp(s1.data, s2.data, s1.len) == 0);
    g_memsink s3;
    print_into(&m1, &a, &s3); /* the same module, printed again */
    CHECK(s3.len == s1.len && memcmp(s3.data, s1.data, s1.len) == 0);

    int rc = 0;
    if (update) {
        FILE *f = fopen(path, "wb");
        CHECK(f != nullptr);
        if (f) {
            CHECK(fwrite(s1.data, 1, s1.len, f) == s1.len);
            CHECK(fclose(f) == 0);
        }
        printf("print_test: wrote %zu bytes\n", s1.len);
    } else {
        FILE *f = fopen(path, "rb");
        CHECK(f != nullptr);
        if (f) {
            char *buf = malloc(s1.len + 2);
            size_t n = buf ? fread(buf, 1, s1.len + 1, f) : 0;
            fclose(f);
            bool same = buf && n == s1.len && memcmp(buf, s1.data, n) == 0;
            CHECK(same);
            if (!same && buf) report_diff(buf, n, s1.data, s1.len);
            free(buf);
        }
    }
    g_mod_free(&m1);
    g_mod_free(&m2);
    g_arena_free(&a);
    return rc;
}

/* Things the examples do not show: quoted names, escapes, i128, the number spellings,
 * volatile, conv, memcpy, memset, aload, astore, a data symbol, an empty function type, and
 * a file name in UTF-8. */
static void test_edges(void) {
    g_mod m;
    OK(g_mod_init(&m, 32));
    g_trap t;
    OK(g_mod_trap(&m, 7, "say \"hi\"\n", 9, -1, &t));
    g_ty p[] = {G_TY_PTR, G_TY_ST}, r[] = {G_TY_ST};
    g_ftype ft, fe;
    OK(g_mod_ftype(&m, p, 2, r, 1, &ft));
    OK(g_mod_ftype(&m, nullptr, 0, nullptr, 0, &fe));
    g_sym ext, dat, f;
    OK(g_mod_extern(&m, "odd name", 8, fe, 3, nullptr, &ext));
    OK(g_mod_data(&m, "tbl", 3, 4, "\x01\xab", 2, &dat));
    g_region body;
    OK(g_mod_func(&m, "e", 1, ft, &f, &body));
    g_b b;
    g_b_init(&b, &m, body);
    g_val ptr = g_region_param(&m, body, 0), st = g_region_param(&m, body, 1);
    g_val big, n8, z8, s1, s2, s3, s4, v;
    OK(g_b_iconst(&b, G_TY_I128, 5, 1, &big));
    OK(g_b_iconst(&b, G_TY_I32, 8, 0, &n8));
    OK(g_b_iconst(&b, G_TY_I8, 0, 0, &z8));
    /* numbers: negative, past 2^16, floats, a NaN payload; a location in a UTF-8 file name */
    uint32_t loc;
    OK(g_mod_loc(&m, "\xed\x95\x9c.low", 7, 7, &loc));
    g_b_set_loc(&b, loc);
    g_val x;
    OK(g_b_iconst(&b, G_TY_I64, UINT64_MAX, 0, &x));
    g_b_set_loc(&b, G_NONE);
    OK(g_b_iconst(&b, G_TY_I64, 100000, 0, &x));
    OK(g_b_iconst(&b, G_TY_I16, 0xFFFF, 0, &x));
    OK(g_b_fconst(&b, G_TY_F32, 0x3FC00000u, &x));
    OK(g_b_fconst(&b, G_TY_F64, 0x8000000000000001ull, &x));
    OK(g_b_fconst(&b, G_TY_F64, 0x7FF0000000000001ull, &x));
    g_val mc[] = {ptr, ptr, n8, st};
    g_ty sty = G_TY_ST;
    g_node nd;
    OK(g_b_op(&b, G_MEMCPY, 0, 0, mc, 4, &sty, 1, 0, &nd));
    s1 = g_node_result(&m, nd, 0);
    g_val ms[] = {ptr, z8, n8, s1};
    OK(g_b_op(&b, G_MEMSET, 0, 0, ms, 4, &sty, 1, 0, &nd));
    s2 = g_node_result(&m, nd, 0);
    g_val la[] = {ptr, s2};
    g_ty lr[] = {G_TY_I32, G_TY_ST};
    OK(g_b_op(&b, G_LOAD, 0, G_NF_VOLATILE, la, 2, lr, 2, 4, &nd));
    s3 = g_node_result(&m, nd, 1);
    g_val aa[] = {ptr, s3};
    OK(g_b_op(&b, G_ALOAD, G_ORDER_ACQUIRE, 0, aa, 2, lr, 2, 0, &nd));
    v = g_node_result(&m, nd, 0);
    g_val sa[] = {ptr, v, g_node_result(&m, nd, 1)};
    OK(g_b_op(&b, G_ASTORE, G_ORDER_RELEASE, 0, sa, 3, &sty, 1, 0, &nd));
    s4 = g_node_result(&m, nd, 0);
    OK(g_b_return(&b, &s4, 1));
    (void)big;

    g_arena a;
    g_arena_init(&a, 0);
    g_memsink out;
    print_into(&m, &a, &out);
    const char *want =
        "gir 1 ptrbits=32\n"
        "trap 7 \"say \\\"hi\\\"\\x0a\" exit=-1\n"
        "file 0 \"\xed\x95\x9c.low\"\n"
        "extern @\"odd name\"() -> () conv=3\n"
        "data @tbl x\"01ab\" align=4\n"
        "\n"
        "func @e(%0: ptr, $1) -> (st) {\n"
        "  %2: i128 = const 0x00000000000000010000000000000005\n"
        "  %3: i32 = const 8\n"
        "  %4: i8 = const 0\n"
        "  !0:7\n"
        "  %5: i64 = const -1\n"
        "  !-\n"
        "  %6: i64 = const 0x00000000000186a0\n"
        "  %7: i16 = const 65535\n"
        "  %8: f32 = const 0x1.8p+0\n"
        "  %9: f64 = const -0x0.0000000000001p-1022\n"
        "  %10: f64 = const nan:0x1\n"
        "  $11 = memcpy %0, %0, %3, $1\n"
        "  $12 = memset %0, %4, %3, $11\n"
        "  %13: i32, $14 = load %0, $12 align=4 volatile\n"
        "  %15: i32, $16 = aload.acquire %0, $14\n"
        "  $17 = astore.release %0, %15, $16\n"
        "  return $17\n"
        "}\n";
    bool same = out.len == strlen(want) && memcmp(out.data, want, out.len) == 0;
    CHECK(same);
    if (!same) report_diff(want, strlen(want), out.data, out.len);
    g_arena_free(&a);
    g_mod_free(&m);
}

/* A sink that fails after `left` bytes. */
typedef struct {
    g_sink sink;
    size_t left;
} failsink;

static g_err fail_write(g_sink *s, const char *p, size_t n) {
    (void)p;
    failsink *f = (failsink *)s;
    if (n > f->left) return G_ERR_IO;
    f->left -= n;
    return G_OK;
}

static void test_failing_sink(void) {
    g_mod m;
    ir_examples_build(&m);
    for (size_t left = 0; left < 400; left += 37) {
        failsink fs = {.sink = {.write = fail_write, .err = G_OK}, .left = left};
        CHECK(g_print_mod(&m, &fs.sink) == G_ERR_IO);
    }
    CHECK(g_print_mod(nullptr, nullptr) == G_ERR_INVALID_ARG);
    g_mod_free(&m);
}

static void test_struct_print(void) {
    g_mod m;
    OK(g_mod_init(&m, 64));
    g_struct st_p, st_u;
    g_sfield pf[] = {{0, G_TY_I32, 1}, {4, G_TY_F32, 2}};
    g_sfield uf[] = {{0, G_TY_I64, 1}, {0, G_TY_F64, 1}};
    OK(g_mod_struct(&m, "pair", 4, 12, 4, pf, 2, &st_p));
    OK(g_mod_struct(&m, "uni", 3, 8, 8, uf, 1 + 1, &st_u));
    g_ty ep[] = {G_TY_PTR, G_TY_I8, G_TY_ST}, er[] = {G_TY_ST};
    g_ftype eft;
    OK(g_mod_ftype(&m, ep, 3, er, 1, &eft));
    g_sym ex, fn, cb;
    g_region fb, cbb;
    uint8_t eext[] = {G_EXT_NONE, G_EXT_SIGN, G_EXT_NONE, G_EXT_NONE};
    OK(g_mod_extern(&m, "ex", 2, eft, 0, eext, &ex));
    g_pabi epa[] = {{G_EXT_NONE, G_PABI_BYVAL, st_p.i}, {G_EXT_NONE, G_PABI_NONE, G_NONE}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
    OK(g_mod_sym_pabi(&m, ex, epa));
    OK(g_mod_func(&m, "cb", 2, eft, &cb, &cbb));
    g_mod_sym(&m, cb)->cabi = true;
    g_pabi cpa[] = {{G_EXT_NONE, G_PABI_SRET, st_u.i}, {G_EXT_NONE, G_PABI_NONE, G_NONE}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
    OK(g_mod_sym_pabi(&m, cb, cpa));
    g_b b;
    g_b_init(&b, &m, cbb);
    g_val st0 = g_region_param(&m, cbb, 2);
    OK(g_b_return(&b, &st0, 1));
    OK(g_mod_func(&m, "drv", 3, eft, &fn, &fb));
    g_mod_sym(&m, fn)->exported = true;
    g_b_init(&b, &m, fb);
    g_val p0 = g_region_param(&m, fb, 0), a1 = g_region_param(&m, fb, 1), s0 = g_region_param(&m, fb, 2), fp;
    g_ftype cft;
    g_pabi cp[] = {{G_EXT_NONE, G_PABI_SRET, st_u.i}, {G_EXT_SIGN, G_PABI_NONE, G_NONE}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
    OK(g_mod_ftype_pabi(&m, ep, 3, er, 1, cp, &cft));
    OK(g_b_symaddr(&b, cb, &fp));
    g_node cn;
    OK(g_b_calli_c(&b, cft, fp, (const g_val[]){p0, a1, s0}, 3, &cn));
    g_val s1 = g_node_result(&m, cn, 0);
    OK(g_b_return(&b, &s1, 1));

    const char *want =
        "gir 1 ptrbits=64\n"
        "struct @pair { 0: i32, 4: f32(2) } size=12 align=4\n"
        "struct @uni { 0: i64, 0: f64 } size=8 align=8\n"
        "extern @ex(ptr byval @pair, i8 sext, st) -> (st)\n"
        "\n"
        "func @cb(%0: ptr sret @uni, %1: i8, $2) -> (st) cabi {\n"
        "  return $2\n"
        "}\n"
        "\n"
        "func @drv(%0: ptr, %1: i8, $2) -> (st) export {\n"
        "  %3: ptr = symaddr @cb\n"
        "  $4 = calli.c %3(%0 sret @uni, %1 sext, $2)\n"
        "  return $4\n"
        "}\n";
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink out, out2;
    print_into(&m, &a, &out);
    print_into(&m, &a, &out2);
    bool same = out.len == strlen(want) && memcmp(out.data, want, out.len) == 0;
    CHECK(same);
    if (!same) report_diff(want, strlen(want), out.data, out.len);
    CHECK(out2.len == out.len && memcmp(out2.data, out.data, out.len) == 0);
    g_arena_free(&a);
    g_mod_free(&m);
}

int main(int argc, char **argv) {
    bool update = argc == 3 && strcmp(argv[1], "--update") == 0;
    if (!(argc == 2 || update)) {
        fprintf(stderr, "usage: print_test [--update] <golden>\n");
        return 2;
    }
    test_golden(argv[argc - 1], update);
    test_edges();
    test_struct_print();
    test_failing_sink();
    failures += ir_ex_failures;
    printf("print_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
