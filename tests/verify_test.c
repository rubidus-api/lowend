/* Tests for the G-IR verifier: the twelve examples and the golden text pass; every rule has
 * at least one rejection with its exact report, written as .gir text where the reader lets
 * the module through and as a module edited in place where the reader or the builder
 * refuses it first; reports go on after the first and stop at the limit; and any module,
 * from mutated text or with its fields overwritten at random, gets an answer. */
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

/* Verifies m; the report goes to *diag (NUL-ended, in a), the first rule to *first. */
static g_err verify(const g_mod *m, g_arena *a, char **diag, g_vrule *first) {
    g_memsink s;
    g_memsink_init(&s, a);
    g_err e = g_verify(m, &s.sink, first);
    g_putn(&s.sink, "", 1);
    *diag = g_sink_err(&s.sink) == G_OK ? s.data : nullptr;
    return e;
}

/* ---- what passes ------------------------------------------------------------------------ */

static void test_examples(void) {
    g_mod m;
    ir_examples_build(&m);
    g_arena a;
    g_arena_init(&a, 0);
    char *diag;
    g_vrule first;
    OK(verify(&m, &a, &diag, &first));
    CHECK(first == G_VR_COUNT && diag != nullptr && diag[0] == '\0');
    OK(g_verify(&m, nullptr, nullptr));
    g_mod_free(&m);
    g_arena_free(&a);
}

static void test_golden(const char *text, size_t n) {
    g_mod m;
    OK(g_parse_mod(&m, text, n, nullptr));
    g_arena a;
    g_arena_init(&a, 0);
    char *diag;
    g_vrule first;
    OK(verify(&m, &a, &diag, &first));
    CHECK(first == G_VR_COUNT && diag != nullptr && diag[0] == '\0');
    if (diag && diag[0]) fprintf(stderr, "verify_test: the golden text is refused:\n%s", diag);
    g_mod_free(&m);
    g_arena_free(&a);
}

/* ---- rejections ------------------------------------------------------------------------- */

/* A module for the edited cases: an extern, then @f whose nodes are, in text order,
 * 1 add, 2 if, 3 yield, 4 yield, 5 load, 6 symaddr, 7 const, 8 return. */
static const char base[] =
    "gir 1 ptrbits=64\n"
    "extern @g(i64, st) -> (i64, st)\n"
    "\n"
    "func @f(%0: i64, %1: i1, %2: ptr, $3) -> (i64, st) {\n"
    "  %4: i64 = add %0, %0\n"
    "  %5: i64 = if %1 {\n"
    "    yield %4\n"
    "  } else {\n"
    "    yield %0\n"
    "  }\n"
    "  %6: i64, $7 = load %2, $3 align=8\n"
    "  %8: ptr = symaddr @f\n"
    "  %9: i8 = const 3\n"
    "  return %5, $7\n"
    "}\n";

/* The k-th node of operation op in the module's order (which is the text order here). */
static g_nodeinfo *node_of(g_mod *m, g_op op, unsigned k) {
    for (uint32_t i = 0; i < m->nodes.len; i++) {
        g_nodeinfo *ni = g_mod_node(m, (g_node){i});
        if (ni->op == op && k-- == 0) return ni;
    }
    return nullptr;
}

static uint32_t index_of(g_mod *m, const g_nodeinfo *ni) {
    return (uint32_t)(ni - (const g_nodeinfo *)g_vec_at(&m->nodes, 0));
}

static g_regioninfo *body_of(g_mod *m, const char *name) {
    g_sym s;
    if (g_mod_find_sym(m, name, strlen(name), &s) != G_OK) return nullptr;
    return g_mod_rgn(m, (g_region){g_mod_sym(m, s)->body});
}

static void e_body(g_mod *m) {
    g_sym f, g;
    if (g_mod_find_sym(m, "f", 1, &f) == G_OK && g_mod_find_sym(m, "g", 1, &g) == G_OK)
        g_mod_sym(m, f)->ftype = g_mod_sym(m, g)->ftype;
}
static void e_ext_func(g_mod *m) { /* a function given an extension, which only an extern says */
    static const uint8_t ext[4] = {G_EXT_ZERO, 0, 0, 0};
    for (uint32_t k = 0; k < m->syms.len; k++) {
        g_syminfo *si = g_vec_at(&m->syms, k);
        if (si->kind == G_SK_FUNC) si->ext = ext;
    }
}
static void e_export_extern(g_mod *m) { /* an extern marked export, which only a function is */
    for (uint32_t k = 0; k < m->syms.len; k++) {
        g_syminfo *si = g_vec_at(&m->syms, k);
        if (si->kind == G_SK_EXTERN) si->exported = true;
    }
}
static void e_cabi_extern(g_mod *m) {
    for (uint32_t k = 0; k < m->syms.len; k++) {
        g_syminfo *si = g_vec_at(&m->syms, k);
        if (si->kind == G_SK_EXTERN) si->cabi = true;
    }
}
static void e_struct_ovf(g_mod *m) {
    g_sfield *fl = g_vec_at(&m->sfields, 0);
    fl->off = UINT64_MAX - 1;
}
static void e_struct_st_ty(g_mod *m) {
    g_sfield *fl = g_vec_at(&m->sfields, 0);
    fl->ty = G_TY_ST;
}
static void e_pabi_bad_st(g_mod *m) {
    static const g_pabi pa[2] = {{G_EXT_NONE, G_PABI_BYVAL, 77}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
    for (uint32_t k = 0; k < m->syms.len; k++) {
        g_syminfo *si = g_vec_at(&m->syms, k);
        if (si->kind == G_SK_FUNC) si->pabi = pa;
    }
}
static void e_pabi_data(g_mod *m) {
    static const g_pabi pa[1] = {{G_EXT_NONE, G_PABI_BYVAL, 0}};
    for (uint32_t k = 0; k < m->syms.len; k++) {
        g_syminfo *si = g_vec_at(&m->syms, k);
        if (si->kind == G_SK_DATA) si->pabi = pa;
    }
}
static void e_pabi_plain_calli(g_mod *m) {
    static const g_pabi pa[2] = {{G_EXT_SIGN, G_PABI_NONE, G_NONE}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
    g_nodeinfo *ci = node_of(m, G_CALLI, 0);
    g_mod_ftypeinfo(m, (g_ftype){ci->aux})->pabi = pa;
}
static void e_pabi_on_func_ft(g_mod *m) {
    static const g_pabi pa[1] = {{G_EXT_SIGN, G_PABI_NONE, G_NONE}};
    for (uint32_t k = 0; k < m->syms.len; k++) {
        g_syminfo *si = g_vec_at(&m->syms, k);
        if (si->kind == G_SK_FUNC) g_mod_ftypeinfo(m, (g_ftype){si->ftype})->pabi = pa;
    }
}
static void e_cabi_flag_add(g_mod *m) {
    node_of(m, G_ADD, 0)->flags |= G_NF_CABI;
}
static void e_ext_range(g_mod *m) { /* an extension past the known ones */
    static const uint8_t ext[2] = {G_EXT_COUNT, 0};
    for (uint32_t k = 0; k < m->syms.len; k++) {
        g_syminfo *si = g_vec_at(&m->syms, k);
        if (si->kind == G_SK_EXTERN) si->ext = ext;
    }
}
static void e_link(g_mod *m) { node_of(m, G_LOAD, 0)->prev = G_NONE; }
static void e_unreached(g_mod *m) {
    g_nodeinfo *iff = node_of(m, G_IF, 0);
    body_of(m, "f")->first = index_of(m, iff);
    iff->prev = G_NONE;
}
static void e_term(g_mod *m) {
    g_regioninfo *then_r = g_mod_rgn(m, (g_region){node_of(m, G_IF, 0)->sub_rgn});
    then_r->first = then_r->last = G_NONE;
}
static void e_term_last(g_mod *m) {
    /* the body's list stops at the const: the return is left out */
    g_nodeinfo *c = node_of(m, G_CONST, 0);
    c->next = G_NONE;
    body_of(m, "f")->last = index_of(m, c);
}
static void e_node(g_mod *m) { node_of(m, G_ADD, 0)->flags |= G_NF_NT; }
static void e_node_sub(g_mod *m) { node_of(m, G_ADD, 0)->sub = 2; }
static void e_operands(g_mod *m) {
    g_nodeinfo *add = node_of(m, G_ADD, 0);
    *(uint32_t *)g_vec_at(&m->args, add->args) = 999999;
}
static void e_results(g_mod *m) { node_of(m, G_ADD, 0)->ty = G_TY_I32; }
static void e_regions(g_mod *m) { g_mod_rgn(m, (g_region){node_of(m, G_IF, 0)->sub_rgn})->kind = G_RK_ELSE; }
static void e_valtype(g_mod *m) { g_mod_val(m, (g_val){node_of(m, G_ADD, 0)->res})->ty = G_TY_NONE; }
static void e_arity(g_mod *m) { node_of(m, G_ADD, 0)->nargs = 1; }
static void e_state(g_mod *m) {
    g_nodeinfo *ld = node_of(m, G_LOAD, 0);
    *(uint32_t *)g_vec_at(&m->args, ld->args + 1) = 0;
}
static void e_const(g_mod *m) {
    g_const *c = g_vec_at(&m->consts, node_of(m, G_CONST, 0)->aux);
    c->lo = 300;
}
static void e_symbol(g_mod *m) { node_of(m, G_SYMADDR, 0)->aux = 99; }
/* A call that would take the token and give none back (a sink): STATE and CALL_SIG refuse it,
 * which keeps one token live at a time for the token walk. */
static void e_sink(g_mod *m) {
    g_sym sink;
    if (g_mod_find_sym(m, "sink", 4, &sink) == G_OK) node_of(m, G_CALL, 0)->aux = sink.i;
}
static void e_trap(g_mod *m) { node_of(m, G_TRAPIF, 0)->aux = 99; }
static void e_trap_term(g_mod *m) { node_of(m, G_TRAP, 0)->aux = 7; }
static void e_fact(g_mod *m) { ((g_factinfo *)g_vec_at(&m->facts, node_of(m, G_FACT, 0)->aux))->hi = 300; }
static void e_fact_aux(g_mod *m) { node_of(m, G_FACT, 0)->aux = 9; }
static void e_ftype(g_mod *m) {
    g_sym g;
    if (g_mod_find_sym(m, "g", 1, &g) == G_OK) g_mod_sym(m, g)->ftype = 77;
}

typedef struct {
    g_vrule rule;   /* the first report's rule */
    const char *text;
    void (*edit)(g_mod *m); /* null: verify the text as read */
    const char *expect;     /* the whole report */
} vcase;

#define F(body) "gir 1 ptrbits=64\n\nfunc @f" body
#define TRAPS "gir 1 ptrbits=64\ntrap 1 \"stop\" exit=1\n\n"

static const vcase cases[] = {
    /* ---- module and structure: edited in place ---- */
    {G_VR_FTYPE, "gir 1 ptrbits=64\nextern @g(st, i32) -> (i64, st)\n", nullptr,
     "@g: parameter 1 of the function type is st but not the last\n"},
    {G_VR_FTYPE, base, e_ftype, "@g: function type 77 does not exist\n"},
    {G_VR_BODY, base, e_body, "@f: parameter count of its body is 4, of its type 2\n"},
    {G_VR_LINK, base, e_link, "@f: node 5 'load': does not link back to its body and the node before it\n"},
    {G_VR_DOM, base, e_unreached,
     "@f: node 2 'yield': uses %?4, which is not visible here\n"
     "node number 0 ('add') belongs to no function\n"},
    {G_VR_TERM, base, e_term, "@f: node 2 'if': its then region is empty; it must end with a terminator\n"},
    {G_VR_TERM, base, e_term_last, "@f: node 7 'const': the body ends here without a terminator\n"},
    {G_VR_NODE, base, e_node, "@f: node 1 'add.nt': 'add' has no .nt form\n"},
    {G_VR_NODE, base, e_node_sub, "@f: node 1 'add': sub byte 2 means nothing here\n"},
    {G_VR_OPERANDS, base, e_operands, "@f: node 1 'add': operand 1 is value 999999, which does not exist\n"},
    {G_VR_RESULTS, base, e_results, "@f: node 1 'add': the node's type is not its first result's\n"},
    {G_VR_REGIONS, base, e_regions, "@f: node 2 'if': region 1 is not one of its regions\n"},
    {G_VR_VALTYPE, base, e_valtype, "@f: node 1 'add': result 1 has no type\n"},
    {G_VR_ARITY, base, e_arity, "@f: node 1 'add': operand count is 1, expected 2\n"},
    {G_VR_STATE, base, e_state, "@f: node 5 'load': its last operand (%0) is i64, expected the state token\n"},
    {G_VR_CONST, base, e_const, "@f: node 7 'const': the constant does not fit i8\n"},
    {G_VR_SYMBOL, base, e_symbol, "@f: node 6 'symaddr': symbol 99 does not exist\n"},
    {G_VR_TRAP, TRAPS "func @f(%0: i1, $1) -> (st) {\n  $2 = trapif %0, $1 code=1\n  return $2\n}\n", e_trap,
     "@f: node 1 'trapif': trap 99 does not exist\n"},
    {G_VR_TRAP, TRAPS "func @f($0) -> () {\n  trap $0 code=1\n}\n", e_trap_term,
     "@f: node 1 'trap': trap 7 does not exist\n"},
    {G_VR_FACT, "gir 1 ptrbits=64\n\nfunc @f(%0: i8) -> () {\n  fact %0 lo=0 hi=9 cert=1\n  return\n}\n", e_fact,
     "@f: node 1 'fact': its bounds do not fit i8\n"},
    {G_VR_FACT, "gir 1 ptrbits=64\n\nfunc @f(%0: i8) -> () {\n  fact %0 lo=0 hi=9 cert=1\n  return\n}\n", e_fact_aux,
     "@f: node 1 'fact': its bounds (9) do not exist\n"},

    /* ---- values and types: text the reader takes ---- */
    {G_VR_DOM,
     F("(%0: i1) -> (i64) {\n  if %0 {\n    %1: i64 = const 1\n    yield\n  } else {\n    yield\n  }\n"
       "  return %1\n}\n"),
     nullptr, "@f: node 5 'return': uses %1, which is not visible here\n"},
    {G_VR_DOM,
     F("(%0: i64) -> (i64) {\n  %1: i64 = block {\n    yield %0\n  }\n  return %0\n}\n\n"
       "func @h() -> (i64) {\n  %0: i64 = const 1\n  return %0\n}\n"),
     nullptr, nullptr /* filled in by test_cross_function */},
    /* ---- state tokens ---- */
    {G_VR_LINEAR,
     F("(%0: ptr, %1: i64, $2) -> (st) {\n  $3 = store %0, %1, $2 align=8\n  $4 = store %0, %1, $2 align=8\n"
       "  return $4\n}\n"),
     nullptr,
     "@f: node 2 'store': uses $2, which this path has used already\n"
     "@f: node 3 'return': leaves $3 unused on this path\n"},
    {G_VR_LINEAR,
     F("(%0: i1, %1: ptr, %2: i64, $3) -> (st) {\n  $4 = if %0 {\n    yield $3\n  } else {\n    yield $3\n  }\n"
       "  $5 = store %1, %2, $3 align=8\n  return $4\n}\n"),
     nullptr,
     "@f: node 4 'store': uses $3, which this path has used already\n"
     "@f: node 5 'return': leaves $5 unused on this path\n"},
    {G_VR_LINEAR,
     TRAPS "func @f(%0: i1, %1: ptr, %2: i64, $3) -> (st) {\n  $4 = block {\n    if %0 {\n      exit 1, $3\n"
           "    } else {\n      yield\n    }\n    trap $3 code=1\n  }\n  $5 = store %1, %2, $3 align=8\n"
           "  return $4\n}\n",
     nullptr,
     "@f: node 6 'store': uses $3, which this path has used already\n"
     "@f: node 7 'return': leaves $5 unused on this path\n"},
    {G_VR_LINEAR,
     F("(%0: i64, %1: ptr, $2) -> (st) {\n  loop (%3: i64 = %0) {\n    $4 = store %1, %0, $2 align=8\n"
       "    next %3\n  }\n  return $2\n}\n"),
     nullptr,
     "@f: node 3 'next': goes round again after using $2, which comes from outside the loop\n"
     "@f: node 3 'next': leaves $4 unused on this path\n"},
    {G_VR_LINEAR, F("($0) -> (st) {\n  $1, $2 = block {\n    yield $0, $0\n  }\n  return $1\n}\n"), nullptr,
     "@f: node 2 'yield': uses $0, which this path has used already\n"
     "@f: node 3 'return': leaves $2 unused on this path\n"},
    {G_VR_CALL_SIG,
     "gir 1 ptrbits=64\nextern @g(i64, st) -> (i64, st)\nextern @sink(i64, st) -> (i64)\n\n"
     "func @f(%0: i1, %1: i64, $2) -> (st) {\n  $3 = if %0 {\n    %4: i64, $5 = call @g(%1, $2)\n    yield $5\n"
     "  } else {\n    yield $2\n  }\n  return $3\n}\n",
     e_sink, "@f: node 2 'call': result count is 2, @sink gives 1\n"},
    {G_VR_DROP, F("(%0: ptr, $1) -> () {\n  return\n}\n"), nullptr,
     "@f: node 1 'return': leaves $1 unused on this path\n"},
    {G_VR_DROP,
     F("(%0: i1, %1: ptr, %2: i64, $3) -> (st) {\n  if %0 {\n    $4 = store %1, %2, $3 align=8\n    yield\n"
       "  } else {\n    yield\n  }\n  return $3\n}\n"),
     nullptr,
     "@f: node 3 'yield': leaves $4 unused on this path\n"
     "@f: node 5 'return': uses $3, which this path has used already\n"},

    {G_VR_TY_INT, F("(%0: i64, %1: i32) -> (i64) {\n  %2: i64 = add %0, %1\n  return %2\n}\n"), nullptr,
     "@f: node 1 'add': operand 2 (%1) is i32, expected i64\n"},
    {G_VR_TY_INT, F("(%0: f64) -> (f64) {\n  %1: f64 = clz %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'clz': operand 1 (%0) is f64, expected an integer\n"},
    {G_VR_TY_INT,
     "gir 1 ptrbits=64\nfile 0 \"a.low\"\n\nfunc @f(%0: i64, %1: i32) -> (i64) {\n  %2: i64 = add %0, %1 !0:12\n"
     "  return %2\n}\n",
     nullptr, "@f: node 1 'add' at \"a.low\":12: operand 2 (%1) is i32, expected i64\n"},
    {G_VR_TY_FLOAT, F("(%0: f64, %1: f32) -> (f64) {\n  %2: f64 = fadd %0, %1\n  return %2\n}\n"), nullptr,
     "@f: node 1 'fadd': operand 2 (%1) is f32, expected f64\n"},
    {G_VR_TY_INT, F("(%0: v4xi32, %1: v4xf32) -> (v4xi32) {\n  %2: v4xi32 = add %0, %1\n  return %2\n}\n"), nullptr,
     "@f: node 1 'add': operand 2 (%1) is v4xf32, expected v4xi32\n"},
    {G_VR_TY_INT, F("(%0: v4xi32) -> (v4xi32) {\n  %1: v4xi32 = shl %0, %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'shl': operand 1 (%0) is v4xi32, expected an integer\n"},
    {G_VR_TY_FLOAT, F("(%0: v4xi32) -> (v4xi32) {\n  %1: v4xi32 = fadd %0, %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'fadd': operand 1 (%0) is v4xi32, expected a float or lanes of floats\n"},
    {G_VR_TY_LANE, F("(%0: v4xf32) -> (v4xf32) {\n  %1: v4xf32 = vfcmp.olt %0, %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'vfcmp.olt': result 1 (%1) is v4xf32, expected v4xi32\n"},
    {G_VR_TY_LANE, F("(%0: v4xf32) -> (v4xi32) {\n  %1: v4xi32 = vicmp.eq %0, %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'vicmp.eq': operand 1 (%0) is v4xf32, expected lanes of integers\n"},
    {G_VR_TY_LANE, F("(%0: v2xf64, %1: v4xi32) -> (v2xf64) {\n  %2: v2xf64 = vsel %1, %0, %0\n  return %2\n}\n"), nullptr,
     "@f: node 1 'vsel': operand 1 (%1) is v4xi32, expected v2xi64\n"},
    {G_VR_TY_LANE, F("(%0: i32) -> (v8xi16) {\n  %1: v8xi16 = splat %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'splat': operand 1 (%0) is i32, expected i16\n"},
    {G_VR_TY_LANE, F("(%0: v2xi64) -> (i64) {\n  %1: i64 = extract %0 lane=2\n  return %1\n}\n"), nullptr,
     "@f: node 1 'extract': lane=2, v2xi64 has 2 lanes\n"},
    {G_VR_TY_LANE, F("(%0: v2xi64, %1: i32) -> (v2xi64) {\n  %2: v2xi64 = insert %0, %1 lane=1\n  return %2\n}\n"), nullptr,
     "@f: node 1 'insert': operand 2 (%1) is i32, expected i64\n"},
    {G_VR_TY_LANE, F("(%0: v8xi16) -> (v8xi16) {\n  %1: v8xi16 = shuffle %0, %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'shuffle': operand 1 (%0) is v8xi16, expected v16xi8\n"},
    {G_VR_TY_LANE, F("(%0: v2xi64, $1) -> (v2xi64, st) export {\n  return %0, $1\n}\n"), nullptr,
     "@f: parameter 0 is v2xi64; a C function takes and gives no lanes\n@f: result 0 is v2xi64; a C function takes and gives no lanes\n"},
    {G_VR_TY_LANE, "gir 1 ptrbits=64\nextern @g(v2xi64) -> ()\n", nullptr,
     "@g: parameter 0 is v2xi64; a C function takes and gives no lanes\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: v2xi64 } size=16 align=16\n", nullptr, "struct field 0 has invalid type v2xi64\n"},
    {G_VR_TY_CMP, F("(%0: f64) -> (i1) {\n  %1: i1 = icmp.eq %0, %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'icmp.eq': operand 1 (%0) is f64, expected an integer or ptr\n"},
    {G_VR_TY_CMP, F("(%0: f64, %1: f32) -> (i1) {\n  %2: i1 = fcmp.olt %0, %1\n  return %2\n}\n"), nullptr,
     "@f: node 1 'fcmp.olt': operand 2 (%1) is f32, expected f64\n"},
    {G_VR_TY_SELECT, F("(%0: i8) -> (i8) {\n  %1: i8 = select %0, %0, %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'select': operand 1 (%0) is i8, expected i1\n"},
    {G_VR_TY_CONV, F("(%0: i64) -> (i32) {\n  %1: i32 = zext %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'zext': result 1 (%1) is i32, expected a wider integer\n"},
    {G_VR_TY_CONV, F("(%0: i64) -> (i64) {\n  %1: i64 = bitcast %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'bitcast': result 1 (%1) is i64, expected another type of the same width, not ptr or st\n"},
    {G_VR_TY_CONV, F("(%0: f64) -> (f64) {\n  %1: f64 = fext %0\n  return %1\n}\n"), nullptr,
     "@f: node 1 'fext': operand 1 (%0) is f64, expected f32\n"},
    {G_VR_TY_MEM, F("(%0: i64, $1) -> (st) {\n  %2: i64, $3 = load %0, $1 align=8\n  return $3\n}\n"), nullptr,
     "@f: node 1 'load': operand 1 (%0) is i64, expected ptr\n"},
    {G_VR_TY_MEM, F("(%0: i64, %1: i64) -> () {\n  readable %0, %1\n  return\n}\n"), nullptr, "@f: node 1 'readable': operand 1 (%0) is i64, expected ptr\n"},
    {G_VR_TY_MEM, F("(%0: ptr, %1: i64, $s) -> (st) {\n  $1 = swapctx %0, %1, $s\n  return $1\n}\n"), nullptr, "@f: node 1 'swapctx': operand 2 (%1) is i64, expected ptr\n"},
    {G_VR_TY_MEM, F("(%0: ptr, %1: i64, $s) -> (st) {\n  $1 = swapctx %1, %0, $s\n  return $1\n}\n"), nullptr, "@f: node 1 'swapctx': operand 1 (%1) is i64, expected ptr\n"},
    {G_VR_TY_MEM, F("(%0: ptr, %1: i32, $s) -> (st) {\n  $1 = newctx %0, %0, %1, %0, %0, $s\n  return $1\n}\n"), nullptr, "@f: node 1 'newctx': operand 3 (%1) is i32, expected i64\n"},
    {G_VR_TY_MEM, F("(%0: ptr, %1: i64, $s) -> (st) {\n  $1 = newctx %0, %0, %1, %0, %1, $s\n  return $1\n}\n"), nullptr, "@f: node 1 'newctx': operand 5 (%1) is i64, expected ptr\n"},
    {G_VR_TY_MEM, F("(%0: ptr, %1: i32) -> () {\n  readable %0, %1\n  return\n}\n"), nullptr, "@f: node 1 'readable': operand 2 (%1) is i32, expected i64\n"},
    {G_VR_TY_MEM, F("(%0: ptr, $1) -> (i1, st) {\n  %2: i1, $3 = load %0, $1 align=1\n  return %2, $3\n}\n"),
     nullptr, "@f: node 1 'load': result 1 (%2) is i1, expected a type memory holds, not i1 or st\n"},
    {G_VR_TY_MEM, F("(%0: ptr, %1: i32) -> (ptr) {\n  %2: ptr = ptradd %0, %1\n  return %2\n}\n"), nullptr,
     "@f: node 1 'ptradd': operand 2 (%1) is i32, expected i64\n"},
    {G_VR_TY_MEM, F("(%0: ptr, %1: i32, $2) -> (st) {\n  $3 = memcpy %0, %0, %1, $2\n  return $3\n}\n"), nullptr,
     "@f: node 1 'memcpy': operand 3 (%1) is i32, expected i64\n"},
    {G_VR_TY_ATOMIC, F("(%0: ptr, $1) -> (i128, st) {\n  %2: i128, $3 = aload.acquire %0, $1\n  return %2, $3\n}\n"),
     nullptr, "@f: node 1 'aload.acquire': result 1 (%2) is i128, expected i8, i16, i32, i64 or ptr\n"},
    {G_VR_TY_ATOMIC, F("(%0: ptr, $1) -> (i64, st) {\n  %2: i64, $3 = aload.release %0, $1\n  return %2, $3\n}\n"),
     nullptr, "@f: node 1 'aload.release': an atomic load cannot be release\n"},
    {G_VR_TY_ATOMIC, F("(%0: ptr, $1) -> (ptr, st) {\n  %2: ptr, $3 = armw.add.relaxed %0, %0, $1\n  return %2, $3\n}\n"),
     nullptr, "@f: node 1 'armw.add.relaxed': operand 2 (%0) is ptr, expected i8, i16, i32 or i64\n"},
    {G_VR_TY_COND, F("(%0: i8) -> () {\n  if %0 {\n    yield\n  } else {\n    yield\n  }\n  return\n}\n"), nullptr,
     "@f: node 1 'if': operand 1 (%0) is i8, expected i1\n"},
    {G_VR_TY_COND, F("(%0: f32) -> () {\n  switch %0 {\n    default {\n      yield\n    }\n  }\n  return\n}\n"),
     nullptr, "@f: node 1 'switch': operand 1 (%0) is f32, expected an integer\n"},
    {G_VR_ALIGN, F("(%0: ptr, $1) -> (i64, st) {\n  %2: i64, $3 = load %0, $1 align=3\n  return %2, $3\n}\n"),
     nullptr, "@f: node 1 'load': align=3 is not a power of two up to 2^30\n"},
    {G_VR_ALIGN, F("($0) -> (st) {\n  %1: ptr, $2 = slot $0 size=0 align=8\n  return $2\n}\n"), nullptr,
     "@f: node 1 'slot': size=0; a slot holds at least one byte\n"},
    {G_VR_CALL_SIG,
     "gir 1 ptrbits=64\nextern @g(i32, st) -> (i32, st)\n\n"
     "func @f(%0: i64, $1) -> (st) {\n  %2: i32, $3 = call @g(%0, $1)\n  return $3\n}\n",
     nullptr, "@f: node 1 'call': argument 1 (%0) is i64, @g takes i32\n"},
    {G_VR_CALL_SIG,
     "gir 1 ptrbits=64\nextern @g(i32, st) -> (i32, st)\n\n"
     "func @f(%0: i32, $1) -> (st) {\n  %2: i64, $3 = call @g(%0, $1)\n  return $3\n}\n",
     nullptr, "@f: node 1 'call': result 1 (%2) is i64, @g gives i32\n"},
    {G_VR_CALL_SIG, F("(%0: i64, $1) -> (st) {\n  $2 = calli %0($1)\n  return $2\n}\n"), nullptr,
     "@f: node 1 'calli': operand 1 (%0) is i64, expected ptr (the address called)\n"},
    {G_VR_SWITCH,
     F("(%0: i8) -> () {\n  switch %0 {\n    case 1 {\n      yield\n    }\n    case 1 {\n      yield\n    }\n"
       "    default {\n      yield\n    }\n  }\n  return\n}\n"),
     nullptr, "@f: node 1 'switch': case 1 appears twice\n"},
    {G_VR_LOOP, F("(%0: i64) -> () {\n  loop (%1: i32 = %0) {\n    yield\n  }\n  return\n}\n"), nullptr,
     "@f: node 1 'loop': initial value 1 (%0) is i64, the loop body takes i32\n"},
    {G_VR_EXIT, F("(%0: i1) -> () {\n  block {\n    exit 1\n  }\n  return\n}\n"), nullptr,
     "@f: node 2 'exit': exit 1 ends the function body; return ends it\n"},
    {G_VR_EXIT, F("(%0: i1) -> () {\n  block {\n    exit 2\n  }\n  return\n}\n"), nullptr,
     "@f: node 2 'exit': exit 2 leaves the function; return ends it\n"},
    {G_VR_EXIT_VALS,
     F("(%0: i1) -> (i64) {\n  %1: i64 = if %0 {\n    yield\n  } else {\n    %2: i64 = const 1\n    yield %2\n"
       "  }\n  return %1\n}\n"),
     nullptr, "@f: node 2 'yield': value count is 0, node 1 'if' gives 1\n"},
    {G_VR_EXIT_VALS,
     F("(%0: i1, %1: i32) -> (i64) {\n  %2: i64 = block {\n    if %0 {\n      exit 1, %1\n    } else {\n"
       "      yield\n    }\n    %3: i64 = const 2\n    yield %3\n  }\n  return %2\n}\n"),
     nullptr, "@f: node 3 'exit': value 1 (%1) is i32, node 1 'block' gives i64\n"},
    {G_VR_NEXT, F("(%0: i1) -> () {\n  block {\n    next\n  }\n  return\n}\n"), nullptr,
     "@f: node 2 'next': next must end a loop body, not a block body\n"},
    {G_VR_NEXT, F("(%0: i64) -> () {\n  loop (%1: i64 = %0) {\n    next\n  }\n  return\n}\n"), nullptr,
     "@f: node 2 'next': value count is 0, the loop body takes 1\n"},
    {G_VR_RETURN, F("(%0: i64) -> (i32) {\n  return %0\n}\n"), nullptr,
     "@f: node 1 'return': value 1 (%0) is i64, the function returns i32\n"},
    {G_VR_TAILCALL,
     "gir 1 ptrbits=64\nextern @g(i32, st) -> (i64, st)\n\nfunc @f(%0: i32, $1) -> (i32, st) {\n"
     "  tailcall @g(%0, $1)\n}\n",
     nullptr, "@f: node 1 'tailcall': @g does not give the function's results\n"},
    /* an extern's narrow integers say their extension; no other type does; i1 is zext */
    {G_VR_EXT, "gir 1 ptrbits=64\nextern @g(i64, i8 sext, i16, st) -> (st)\n", nullptr,
     "@g: parameter 2 (i16) says no extension: write sext or zext\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\nextern @g(i8 zext) -> (i1 zext, i8)\n", nullptr,
     "@g: result 1 (i8) says no extension: write sext or zext\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\nextern @g(i32 sext) -> ()\n", nullptr,
     "@g: parameter 0 (i32) is not narrow and takes no extension\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\nextern @g(i8 zext, st zext) -> (st)\n", nullptr,
     "@g: parameter 1 (st) is not narrow and takes no extension\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\nextern @g(i64) -> (ptr zext)\n", nullptr,
     "@g: result 0 (ptr) is not narrow and takes no extension\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\nextern @g(i1 sext) -> ()\n", nullptr, "@g: parameter 0 (i1) takes zext, not sext\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\nextern @g(i1 zext) -> ()\n", e_ext_range, "@g: parameter 0 has no known extension\n"},
    {G_VR_EXT, F("(%0: i64) -> (i64) {\n  return %0\n}\n"), e_ext_func, "@f: only an extern says extensions\n"},
    {G_VR_EXPORT, F("(%0: i64, $1) -> (i64, i64, st) export {\n  return %0, %0, $1\n}\n"), nullptr,
     "@f: a function marked export gives at most one value besides st (C returns one), not 2\n"},
    {G_VR_EXPORT, F("(%0: i64, $1) -> (i64, i64, st) cabi {\n  return %0, %0, $1\n}\n"), nullptr,
     "@f: a function marked cabi gives at most one value besides st (C returns one), not 2\n"},
    {G_VR_EXPORT, F("(%0: i64) -> (i64) export cabi {\n  return %0\n}\n"), nullptr,
     "@f: export already uses the C ABI; leave cabi out\n"},
    {G_VR_EXPORT, "gir 1 ptrbits=64\nextern @g(i64) -> ()\n", e_export_extern, "@g: only a function is marked export\n"},
    {G_VR_EXPORT, "gir 1 ptrbits=64\nextern @g(i64) -> ()\n", e_cabi_extern, "@g: only a function is marked cabi\n"},
    /* struct layouts, byval/sret, cabi, calli.c */
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=0 align=4\n", nullptr,
     "struct size is 0; a struct holds at least one byte\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=4 align=3\n", nullptr,
     "struct align=3 is not a power of two up to 2^30\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=6 align=4\n", nullptr,
     "struct size=6 is not a multiple of align=4\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s {} size=4 align=4\n", nullptr,
     "struct has no fields\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=4 align=4\n", e_struct_st_ty,
     "struct field 0 has invalid type st\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32(0) } size=4 align=4\n", nullptr,
     "struct field 0 has count 0\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i64 } size=4 align=4\n", nullptr,
     "struct field 0 lies past size=4\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i64 } size=8 align=8\n", e_struct_ovf,
     "struct field 0 lies past size=8\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=4 align=4\nextern @g(i64 byval @s) -> ()\n", nullptr,
     "@g: parameter 0 is i64; byval and sret take ptr\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=4 align=4\nextern @g(i64, ptr sret @s) -> ()\n", nullptr,
     "@g: sret must be parameter 0, not 1\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=4 align=4\nextern @g(ptr sret @s) -> (i64)\n", nullptr,
     "@g: a signature with sret gives no value besides st, not 1\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=4 align=4\n\nfunc @f(%0: ptr byval @s) -> () {\n  return\n}\n", nullptr,
     "@f: only a function marked export or cabi takes byval or sret\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=4 align=4\n\nfunc @f(%0: ptr, $1) -> (st) export {\n  return $1\n}\n", e_pabi_bad_st,
     "@f: parameter 0 names struct 77, which does not exist\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\nstruct @s { 0: i32 } size=4 align=4\ndata @d x\"00000000\" align=4\n", e_pabi_data,
     "@d: only a function or extern takes byval or sret\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\n\nfunc @f(%0: ptr, %1: i8, $2) -> (st) {\n  $3 = calli %0(%1, $2)\n  return $3\n}\n", e_pabi_plain_calli,
     "@f: node 1 'calli': only calli.c carries argument ABI modifiers\n"},
    {G_VR_STRUCT, "gir 1 ptrbits=64\n\nfunc @f(%0: i8) -> () {\n  return\n}\n", e_pabi_on_func_ft,
     "@f: a function type carrying argument modifiers belongs to calli.c\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\n\nfunc @f(%0: ptr, %1: i8, $2) -> (st) {\n  $3 = calli.c %0(%1, $2)\n  return $3\n}\n", nullptr,
     "@f: node 1 'calli': argument 0 (i8) says no extension: write sext or zext\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\n\nfunc @f(%0: ptr, %1: i1, $2) -> (st) {\n  $3 = calli.c %0(%1 sext, $2)\n  return $3\n}\n", nullptr,
     "@f: node 1 'calli': argument 0 (i1) takes zext, not sext\n"},
    {G_VR_EXT, "gir 1 ptrbits=64\n\nfunc @f(%0: ptr, %1: i32, $2) -> (st) {\n  $3 = calli.c %0(%1 sext, $2)\n  return $3\n}\n", nullptr,
     "@f: node 1 'calli': argument 0 (i32) is not narrow and takes no extension\n"},
    {G_VR_CALL_SIG, "gir 1 ptrbits=64\n\nfunc @f(%0: ptr, $1) -> (st) {\n  %2: i64, %3: i64, $4 = calli.c %0($1)\n  return $4\n}\n", nullptr,
     "@f: node 1 'calli': calli.c gives at most one value besides st (C returns one), not 2\n"},
    {G_VR_NODE, F("(%0: i64) -> (i64) {\n  %1: i64 = add %0, %0\n  return %1\n}\n"), e_cabi_flag_add,
     "@f: node 1 'add': 'add' cannot be calli.c\n"},
};

/* Extensions in the right places pass: before and after the parameter/result boundary; so do
 * functions marked export with one result besides st or none. */
static void test_ext_pass(void) {
    static const char *const pass[] = {
        "gir 1 ptrbits=64\nextern @g(i8 sext) -> (i64)\n",
        "gir 1 ptrbits=64\nextern @g(i64) -> (i8 zext)\n",
        "gir 1 ptrbits=64\nextern @g(i8 zext, i64, i8 sext, i16 zext, i16 sext, i1 zext, ptr, st) -> (i16 sext, i32, st)\n",
        /* export, with one result and the state token, or none */
        "gir 1 ptrbits=64\n\nfunc @f(%0: i8, $1) -> (i8, st) export {\n  return %0, $1\n}\n",
        "gir 1 ptrbits=64\n\nfunc @f(%0: i8) -> () export {\n  return\n}\n",
        "gir 1 ptrbits=64\nstruct @pair { 0: i32, 4: f32 } size=8 align=4\nstruct @uni { 0: i64, 0: f64 } size=8 align=8\n"
        "extern @g(ptr byval @pair, i8 sext, st) -> (st)\n\n"
        "func @cb(%0: ptr sret @uni, %1: ptr byval @pair, $2) -> (st) cabi {\n  return $2\n}\n\n"
        "func @drv(%0: ptr, %1: ptr, %2: i8, $3) -> (st) export {\n"
        "  %4: ptr = symaddr @cb\n  $5 = calli.c %4(%0 sret @uni, %1 byval @pair, $3)\n"
        "  $6 = call @g(%1, %2, $5)\n  return $6\n}\n",
    };
    for (size_t i = 0; i < sizeof pass / sizeof pass[0]; i++) {
        g_mod m;
        CHECK(g_parse_mod(&m, pass[i], strlen(pass[i]), nullptr) == G_OK);
        g_vrule first;
        g_err e = g_verify(&m, nullptr, &first);
        CHECK(e == G_OK);
        if (e != G_OK) fprintf(stderr, "verify_test: extension text %zu refused (%s)\n", i, g_vrule_name(first));
        g_mod_free(&m);
    }
}

static void test_cases(void) {
    bool covered[G_VR_COUNT] = {false};
    g_arena a;
    g_arena_init(&a, 0);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const vcase *c = &cases[i];
        if (c->expect == nullptr) continue;
        g_mod m;
        g_err pe = g_parse_mod(&m, c->text, strlen(c->text), nullptr);
        CHECK(pe == G_OK);
        if (pe != G_OK) {
            fprintf(stderr, "verify_test: case %zu (%s) does not read\n", i, g_vrule_name(c->rule));
            g_mod_free(&m);
            continue;
        }
        if (c->edit) {
            /* the edit must be what breaks the module */
            g_vrule before;
            CHECK(g_verify(&m, nullptr, &before) == G_OK);
            c->edit(&m);
        }
        char *diag;
        g_vrule first;
        g_err e = verify(&m, &a, &diag, &first);
        bool ok = e == G_ERR_VERIFY && first == c->rule && diag && strcmp(diag, c->expect) == 0;
        CHECK(ok);
        if (!ok)
            fprintf(stderr, "verify_test: case %zu wants %s:\n%sgot %s (%s):\n%s", i, g_vrule_name(c->rule), c->expect,
                    g_vrule_name(first), g_err_name(e), diag ? diag : "(no report)\n");
        if (ok) covered[c->rule] = true;
        g_mod_free(&m);
    }
    for (unsigned r = 0; r < G_VR_COUNT; r++) {
        if (r == G_VR_UNREACHED || r == G_VR_DEPTH) continue; /* test_unreached, test_depth */
        CHECK(covered[r]);
        if (!covered[r]) fprintf(stderr, "verify_test: rule %s has no rejection test\n", g_vrule_name((g_vrule)r));
    }
    g_arena_free(&a);
}

/* State tokens: shapes that use each token once on every path pass. */
static void test_tokens(void) {
    static const char *const pass[] = {
        /* used on the path that returns early and again on the one that goes on */
        F("(%0: i1, %1: ptr, %2: i64, $3) -> (st) {\n  if %0 {\n    $4 = store %1, %2, $3 align=8\n"
          "    return $4\n  } else {\n    yield\n  }\n  return $3\n}\n"),
        /* each arm passes the token out */
        F("(%0: i1, $1) -> (st) {\n  $2 = if %0 {\n    yield $1\n  } else {\n    yield $1\n  }\n  return $2\n}\n"),
        F("(%0: i8, $1) -> (st) {\n  $2 = switch %0 {\n    case 1 {\n      yield $1\n    }\n    default {\n"
          "      yield $1\n    }\n  }\n  return $2\n}\n"),
        /* a token from outside a loop, used only on the path that leaves it */
        F("(%0: i1, %1: i64, $2) -> (st) {\n  $3 = loop (%4: i64 = %1) {\n    if %0 {\n      exit 1, $2\n"
          "    } else {\n      yield\n    }\n    next %4\n  }\n  return $3\n}\n"),
        /* a loop's token parameter, used every round */
        F("(%0: ptr, %1: i64, $2) -> (st) {\n  $3 = loop ($4 = $2) {\n    $5 = store %0, %1, $4 align=8\n"
          "    next $5\n  }\n  return $3\n}\n"),
        /* an exit past a block that ends in trap: the token goes on only through the exit */
        TRAPS "func @f(%0: i1, $1) -> (st) {\n  $2 = block {\n    if %0 {\n      exit 1, $1\n    } else {\n"
              "      yield\n    }\n    trap $1 code=1\n  }\n  return $2\n}\n",
    };
    g_arena a;
    g_arena_init(&a, 0);
    for (size_t i = 0; i < sizeof pass / sizeof pass[0]; i++) {
        g_mod m;
        g_err pe = g_parse_mod(&m, pass[i], strlen(pass[i]), nullptr);
        CHECK(pe == G_OK);
        if (pe == G_OK) {
            char *diag;
            g_vrule first;
            g_err e = verify(&m, &a, &diag, &first);
            CHECK(e == G_OK);
            if (e != G_OK) fprintf(stderr, "verify_test: token shape %zu is refused:\n%s", i, diag ? diag : "");
        }
        g_mod_free(&m);
    }
    g_arena_free(&a);
}

/* 150 tokens in view, so the sets span three words: a block whose exit carries a token out
 * passes, and a token from the third word used again after the block is caught. */
static void test_many_tokens(void) {
    enum { CHAIN = 150 };
    static char text[16384];
    for (int bad_use = 0; bad_use < 2; bad_use++) {
        size_t n = (size_t)snprintf(text, sizeof text, "gir 1 ptrbits=64\n\nfunc @f(%%0: i1, %%1: ptr, %%2: i64, $3) -> (st) {\n");
        for (int i = 0; i < CHAIN; i++)
            n += (size_t)snprintf(text + n, sizeof text - n, "  $%d = store %%1, %%2, $%d align=8\n", 4 + i, 3 + i);
        n += (size_t)snprintf(text + n, sizeof text - n,
                              "  $154 = block {\n    if %%0 {\n      $155 = store %%1, %%2, $153 align=8\n"
                              "      exit 1, $155\n    } else {\n      yield\n    }\n    yield $153\n  }\n%s"
                              "  return $154\n}\n",
                              bad_use ? "  $156 = store %1, %2, $140 align=8\n" : "");
        g_arena a;
        g_arena_init(&a, 0);
        g_mod m;
        CHECK(n < sizeof text && g_parse_mod(&m, text, n, nullptr) == G_OK);
        char *diag;
        g_vrule first;
        g_err e = verify(&m, &a, &diag, &first);
        if (!bad_use) {
            CHECK(e == G_OK);
        } else {
            CHECK(e == G_ERR_VERIFY && first == G_VR_LINEAR && diag &&
                  strcmp(diag, "@f: node 157 'store': uses $140, which this path has used already\n"
                               "@f: node 158 'return': leaves $156 unused on this path\n") == 0);
        }
        if (diag && diag[0]) fprintf(stderr, "%s", bad_use ? "" : diag);
        g_mod_free(&m);
        g_arena_free(&a);
    }
}

/* Lengths and offsets are as wide as a pointer: i32 passes at ptrbits=32, not at 64. */
static void test_ptr_width(void) {
    static const char text[] =
        "gir 1 ptrbits=32\n"
        "\n"
        "func @e(%0: ptr, %1: i32, $2) -> (ptr, st) {\n"
        "  %3: i8 = const 0\n"
        "  $4 = memcpy %0, %0, %1, $2\n"
        "  $5 = memset %0, %3, %1, $4\n"
        "  %6: ptr = ptradd %0, %1\n"
        "  return %6, $5\n"
        "}\n";
    g_mod m;
    OK(g_parse_mod(&m, text, sizeof text - 1, nullptr));
    OK(g_verify(&m, nullptr, nullptr));
    g_mod_free(&m);
    char wide[sizeof text];
    memcpy(wide, text, sizeof text);
    memcpy(strstr(wide, "32"), "64", 2);
    OK(g_parse_mod(&m, wide, sizeof wide - 1, nullptr));
    g_arena a;
    g_arena_init(&a, 0);
    char *diag;
    g_vrule first;
    CHECK(verify(&m, &a, &diag, &first) == G_ERR_VERIFY && first == G_VR_TY_MEM);
    CHECK(diag && strcmp(diag,
                         "@e: node 2 'memcpy': operand 3 (%1) is i32, expected i64\n"
                         "@e: node 3 'memset': operand 3 (%1) is i32, expected i64\n"
                         "@e: node 4 'ptradd': operand 2 (%1) is i32, expected i64\n") == 0);
    g_mod_free(&m);
    g_arena_free(&a);
}

/* A value of another function is not visible: @f's yield uses @h's constant. */
static void test_cross_function(void) {
    const vcase *c = nullptr;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) if (cases[i].expect == nullptr) c = &cases[i];
    CHECK(c != nullptr && c->rule == G_VR_DOM);
    if (c == nullptr) return;
    g_mod m;
    OK(g_parse_mod(&m, c->text, strlen(c->text), nullptr));
    g_nodeinfo *y = node_of(&m, G_EXIT, 0);
    g_nodeinfo *k = node_of(&m, G_CONST, 0);
    *(uint32_t *)g_vec_at(&m.args, y->args) = k->res;
    g_arena a;
    g_arena_init(&a, 0);
    char *diag;
    g_vrule first;
    CHECK(verify(&m, &a, &diag, &first) == G_ERR_VERIFY && first == G_VR_DOM);
    CHECK(diag && strcmp(diag, "@f: node 2 'yield': uses %?2, which is not visible here\n") == 0);
    g_mod_free(&m);
    g_arena_free(&a);
}

/* A node no function reaches, with the functions otherwise whole. */
static void test_unreached(void) {
    g_mod m;
    OK(g_parse_mod(&m, base, strlen(base), nullptr));
    /* drop the const from @f's list: the symaddr links straight to the return */
    g_nodeinfo *sa = node_of(&m, G_SYMADDR, 0), *c = node_of(&m, G_CONST, 0), *ret = node_of(&m, G_RETURN, 0);
    sa->next = index_of(&m, ret);
    ret->prev = index_of(&m, sa);
    g_arena a;
    g_arena_init(&a, 0);
    char *diag;
    g_vrule first;
    CHECK(verify(&m, &a, &diag, &first) == G_ERR_VERIFY && first == G_VR_UNREACHED);
    char want[64];
    snprintf(want, sizeof want, "node number %u ('const') belongs to no function\n", index_of(&m, c));
    CHECK(diag && strcmp(diag, want) == 0);
    g_mod_free(&m);
    g_arena_free(&a);
}

/* Nesting: 256 blocks inside the body pass, one more does not; the reader draws the same
 * line. */
static void build_nest(g_mod *m, unsigned blocks) {
    OK(g_mod_init(m, 64));
    g_ftype ft;
    OK(g_mod_ftype(m, nullptr, 0, nullptr, 0, &ft));
    g_sym s;
    g_region r;
    OK(g_mod_func(m, "deep", 4, ft, &s, &r));
    g_b b;
    g_b_init(&b, m, r);
    g_region outer[300];
    for (unsigned k = 0; k < blocks; k++) {
        g_node n;
        outer[k] = b.at;
        OK(g_b_block(&b, nullptr, 0, &n, &r));
        g_b_at(&b, r);
    }
    OK(g_b_exit(&b, 0, nullptr, 0));
    for (unsigned k = blocks; k-- > 0;) {
        g_b_at(&b, outer[k]);
        if (k == 0) OK(g_b_return(&b, nullptr, 0));
        else OK(g_b_exit(&b, 0, nullptr, 0));
    }
}

static void test_depth(void) {
    g_arena a;
    g_arena_init(&a, 0);
    g_mod m;
    build_nest(&m, G_MAX_DEPTH);
    OK(g_verify(&m, nullptr, nullptr));
    g_memsink text;
    g_memsink_init(&text, &a);
    OK(g_print_mod(&m, &text.sink));
    g_mod back;
    OK(g_parse_mod(&back, text.data, text.len, nullptr)); /* the reader takes the same depth */
    OK(g_verify(&back, nullptr, nullptr));
    g_mod_free(&back);
    g_mod_free(&m);

    build_nest(&m, G_MAX_DEPTH + 1);
    char *diag;
    g_vrule first;
    CHECK(verify(&m, &a, &diag, &first) == G_ERR_VERIFY && first == G_VR_DEPTH);
    CHECK(diag && strcmp(diag, "@deep: node 257 'block': its regions nest deeper than 256\n") == 0);
    g_memsink_init(&text, &a);
    OK(g_print_mod(&m, &text.sink));
    CHECK(g_parse_mod(&back, text.data, text.len, nullptr) == G_ERR_PARSE); /* nor the reader */
    g_mod_free(&back);
    g_mod_free(&m);
    g_arena_free(&a);
}

/* Reports go on after the first, in text order, and stop at fifty. */
static void test_report_limit(void) {
    char text[16384];
    size_t n = (size_t)snprintf(text, sizeof text, "gir 1 ptrbits=64\n\nfunc @f(%%0: i64, %%1: i32) -> (i64) {\n");
    for (unsigned k = 0; k < 60; k++)
        n += (size_t)snprintf(text + n, sizeof text - n, "  %%%u: i64 = add %%0, %%1\n", k + 2);
    n += (size_t)snprintf(text + n, sizeof text - n, "  return %%0\n}\n");
    g_mod m;
    OK(g_parse_mod(&m, text, n, nullptr));
    g_arena a;
    g_arena_init(&a, 0);
    char *diag;
    g_vrule first;
    CHECK(verify(&m, &a, &diag, &first) == G_ERR_VERIFY && first == G_VR_TY_INT);
    unsigned lines = 0;
    for (const char *p = diag; p && *p; p++) lines += *p == '\n';
    CHECK(lines == 51);
    CHECK(diag && strstr(diag, "@f: node 2 'add': operand 2 (%1) is i32, expected i64\n") != nullptr);
    CHECK(diag && strstr(diag, "\ntoo many errors; stopping the report\n") != nullptr);
    CHECK(diag && strstr(diag, "node 51 ") == nullptr);
    g_mod_free(&m);
    g_arena_free(&a);
}

/* ---- any module gets an answer ---------------------------------------------------------- */

static uint64_t rng(uint64_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

/* Replaces one value number (%n, $n) or one type name with another, which keeps the text
 * readable more often than a byte edit and reaches the verifier's rules. */
static size_t token_edit(char *buf, size_t len, size_t cap, uint64_t *seed) {
    static const char *const types[] = {"i1", "i8", "i16", "i32", "i64", "i128", "f32", "f64", "ptr"};
    size_t start = len ? (size_t)(rng(seed) % len) : 0;
    for (size_t k = 0; k < len; k++) {
        size_t i = (start + k) % len;
        size_t old = 0;
        char repl[8];
        if ((buf[i] == '%' || buf[i] == '$') && i + 1 < len && buf[i + 1] >= '0' && buf[i + 1] <= '9') {
            i++;
            while (i + old < len && buf[i + old] >= '0' && buf[i + old] <= '9') old++;
            snprintf(repl, sizeof repl, "%u", (unsigned)(rng(seed) % 24));
        } else if ((buf[i] == 'i' || buf[i] == 'f' || buf[i] == 'p') && (i == 0 || buf[i - 1] == ' ' || buf[i - 1] == '(')) {
            for (size_t t = 0; t < sizeof types / sizeof types[0]; t++) {
                size_t tl = strlen(types[t]);
                if (i + tl <= len && memcmp(buf + i, types[t], tl) == 0 && (i + tl == len || buf[i + tl] == ',' ||
                                                                         buf[i + tl] == ')' || buf[i + tl] == ' ' ||
                                                                         buf[i + tl] == '\n'))
                    old = tl;
            }
            if (old == 0) continue;
            snprintf(repl, sizeof repl, "%s", types[rng(seed) % (sizeof types / sizeof types[0])]);
        } else {
            continue;
        }
        size_t rl = strlen(repl);
        if (len - old + rl > cap) return len;
        memmove(buf + i + rl, buf + i + old, len - i - old);
        memcpy(buf + i, repl, rl);
        return len - old + rl;
    }
    return len;
}

/* Text: what the reader takes from mutated golden text, the verifier answers. */
static void test_mutated_text(const char *golden, size_t n, unsigned count) {
    static const char alphabet[] = "{}(),=:!%$-@\"\n ;x0123456789abcdefpvi.styield";
    char *buf = malloc(n + 64);
    CHECK(buf != nullptr);
    if (!buf) return;
    uint64_t seed = 0xD1B54A32D192ED03ull;
    unsigned read = 0, passed = 0;
    for (unsigned it = 0; it < count; it++) {
        memcpy(buf, golden, n);
        size_t len = n;
        unsigned edits = 1 + (unsigned)(rng(&seed) % 4);
        for (unsigned e = 0; e < edits; e++) {
            if (it & 1) {
                len = token_edit(buf, len, n + 63, &seed);
                continue;
            }
            size_t pos = len ? (size_t)(rng(&seed) % len) : 0;
            uint64_t r = rng(&seed);
            char c = (r & 1) ? alphabet[(r >> 8) % (sizeof alphabet - 1)] : (char)(r >> 16);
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
            read++;
            g_arena a;
            g_arena_init(&a, 0);
            char *diag;
            g_vrule first;
            g_err e = verify(&m, &a, &diag, &first); /* with a report, so its wording runs too */
            CHECK(e == G_OK || e == G_ERR_VERIFY);
            CHECK(diag != nullptr && (e == G_OK) == (diag[0] == '\0'));
            passed += e == G_OK;
            g_arena_free(&a);
        }
        g_mod_free(&m);
    }
    free(buf);
    printf("verify_test: %u mutated texts, %u read, %u of them pass the verifier\n", count, read, passed);
}

/* Fields: one field of the examples overwritten with a random or nearby number. */
static uint32_t pick(uint64_t r, uint32_t near) {
    switch (r % 4) {
    case 0: return (uint32_t)(r >> 32);
    case 1: return G_NONE;
    case 2: return near + (uint32_t)((r >> 8) % 3);
    default: return (uint32_t)((r >> 8) % (near + 2));
    }
}

static void test_broken_fields(unsigned count) {
    uint64_t seed = 0x2545F4914F6CDD1Dull;
    unsigned refused = 0;
    for (unsigned it = 0; it < count; it++) {
        g_mod m;
        ir_examples_build(&m);
        unsigned edits = 1 + (unsigned)(rng(&seed) % 3);
        for (unsigned e = 0; e < edits; e++) {
            uint64_t r = rng(&seed);
            uint64_t r2 = rng(&seed);
            switch (r % 8) {
            case 0: {
                g_nodeinfo *ni = g_mod_node(&m, (g_node){(uint32_t)((r >> 8) % m.nodes.len)});
                uint32_t *f[] = {&ni->args, &ni->nargs, &ni->res, &ni->nres, &ni->aux, &ni->sub_rgn,
                                 &ni->nsub, &ni->rgn, &ni->prev, &ni->next, &ni->loc};
                *f[(r >> 40) % 11] = pick(r2, m.nodes.len);
                break;
            }
            case 1: {
                g_nodeinfo *ni = g_mod_node(&m, (g_node){(uint32_t)((r >> 8) % m.nodes.len)});
                uint8_t *f[] = {&ni->op, &ni->sub, &ni->ty, &ni->flags};
                *f[(r >> 40) % 4] = (uint8_t)(r2 % ((r2 >> 9) & 1 ? 256 : 12));
                break;
            }
            case 2: {
                g_valinfo *vi = g_mod_val(&m, (g_val){(uint32_t)((r >> 8) % m.vals.len)});
                if ((r >> 40) % 3 == 0) vi->ty = (uint8_t)(r2 % 12);
                else if ((r >> 40) % 3 == 1) vi->at = pick(r2, m.nodes.len);
                else vi->idx = pick(r2, 3);
                break;
            }
            case 3: {
                g_regioninfo *ri = g_mod_rgn(&m, (g_region){(uint32_t)((r >> 8) % m.rgns.len)});
                uint32_t *f[] = {&ri->params, &ri->nparams, &ri->first, &ri->last, &ri->parent};
                if ((r >> 40) % 6 == 5) ri->kind = (uint8_t)(r2 % 8);
                else *f[(r >> 40) % 5] = pick(r2, m.nodes.len);
                break;
            }
            case 4:
                *(uint32_t *)g_vec_at(&m.args, (uint32_t)((r >> 8) % m.args.len)) = pick(r2, m.vals.len);
                break;
            case 5: {
                g_syminfo *si = g_mod_sym(&m, (g_sym){(uint32_t)((r >> 8) % m.syms.len)});
                if ((r >> 40) % 3 == 0) si->ftype = pick(r2, m.ftypes.len);
                else if ((r >> 40) % 3 == 1) si->body = pick(r2, m.rgns.len);
                else si->kind = (uint8_t)(r2 % 4);
                break;
            }
            case 6: {
                g_ftypeinfo *fi = g_mod_ftypeinfo(&m, (g_ftype){(uint32_t)((r >> 8) % m.ftypes.len)});
                uint32_t *f[] = {&fi->params, &fi->nparams, &fi->results, &fi->nres};
                *f[(r >> 40) % 4] = pick(r2, m.tys.len);
                break;
            }
            default:
                if ((r >> 40) & 1) {
                    *(uint8_t *)g_vec_at(&m.tys, (uint32_t)((r >> 8) % m.tys.len)) = (uint8_t)(r2 % 12);
                } else {
                    g_const *c = g_vec_at(&m.consts, (uint32_t)((r >> 8) % m.consts.len));
                    if ((r2 >> 60) & 1) c->hi = r2 >> 8;
                    else c->lo = (r2 >> 3) % 512;
                }
                break;
            }
        }
        g_arena a;
        g_arena_init(&a, 0);
        char *diag;
        g_vrule first;
        g_err e = verify(&m, &a, &diag, &first);
        CHECK(e == G_OK || e == G_ERR_VERIFY);
        CHECK(diag != nullptr && (e == G_OK) == (diag[0] == '\0'));
        refused += e == G_ERR_VERIFY;
        g_arena_free(&a);
        g_mod_free(&m);
    }
    printf("verify_test: %u modules with broken fields, %u refused\n", count, refused);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: verify_test <golden>\n");
        return 2;
    }
    size_t n = 0;
    char *golden = read_file(argv[1], &n);
    CHECK(golden != nullptr);
    if (!golden) return 1;
    unsigned count = 20000;
    const char *env = getenv("LOWEND_FUZZ_COUNT");
    if (env && *env) count = (unsigned)strtoul(env, nullptr, 10);
    test_examples();
    test_golden(golden, n);
    test_cases();
    test_ext_pass();
    test_tokens();
    test_many_tokens();
    test_cross_function();
    test_ptr_width();
    test_unreached();
    test_depth();
    test_report_limit();
    test_mutated_text(golden, n, count);
    test_broken_fields(count);
    free(golden);
    failures += ir_ex_failures;
    printf("verify_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
