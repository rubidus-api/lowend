/* Tests for the G-IR data and the builder: twelve example functions built through the
 * builder, the structural invariants of what they build, the builder's refusals, and the
 * same module built twice giving the same data. tests/verify_test.c checks that the verifier
 * takes these examples. */
#include "g_ir.h"
#include "ir_examples.h"

#include <stdio.h>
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

/* ---- structural invariants -------------------------------------------------------------- */

static void check_region(const g_mod *m, g_region r, uint32_t *seen_nodes) {
    const g_regioninfo *ri = g_mod_rgn(m, r);
    for (uint32_t k = 0; k < ri->nparams; k++) {
        const g_valinfo *v = g_mod_val(m, (g_val){ri->params + k});
        CHECK(v->def == G_VD_PARAM && v->at == r.i && v->idx == k);
    }
    CHECK(ri->first != G_NONE); /* every region ends with a terminator */
    uint32_t prev = G_NONE;
    for (uint32_t n = ri->first; n != G_NONE;) {
        CHECK(n < m->nodes.len);
        if (n >= m->nodes.len) return;
        const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        (*seen_nodes)++;
        CHECK(ni->rgn == r.i);
        CHECK(ni->prev == prev);
        CHECK(ni->op < G_OP_COUNT);
        bool term = g_op_kind((g_op)ni->op) == G_OPK_TERM;
        CHECK(term == (ni->next == G_NONE)); /* the terminator, and only it, is last */
        CHECK(n == ri->last || !term);
        CHECK(ni->args + ni->nargs <= m->args.len);
        for (uint32_t k = 0; k < ni->nargs; k++) CHECK(g_mod_arg(m, ni, k) < m->vals.len);
        CHECK(ni->res + ni->nres <= m->vals.len);
        for (uint32_t k = 0; k < ni->nres; k++) {
            const g_valinfo *v = g_mod_val(m, (g_val){ni->res + k});
            CHECK(v->def == G_VD_RESULT && v->at == n && v->idx == k);
        }
        CHECK(ni->ty == (ni->nres ? g_mod_val(m, (g_val){ni->res})->ty : G_TY_NONE));
        bool region = g_op_kind((g_op)ni->op) == G_OPK_REGION;
        CHECK(region == (ni->nsub > 0));
        for (uint32_t k = 0; k < ni->nsub; k++) {
            g_region sub = {ni->sub_rgn + k};
            CHECK(g_mod_rgn(m, sub)->parent == n);
            check_region(m, sub, seen_nodes);
        }
        g_shape s = g_op_shape((g_op)ni->op, (ni->flags & G_NF_NT) != 0);
        CHECK(s.ok);
        if (s.state) CHECK(g_mod_val(m, (g_val){g_mod_arg(m, ni, ni->nargs - 1)})->ty == G_TY_ST);
        prev = n;
        n = ni->next;
    }
}

/* Every node is reached from a function body exactly once. */
static void check_module(const g_mod *m) {
    uint32_t seen = 0;
    for (uint32_t i = 0; i < m->syms.len; i++) {
        const g_syminfo *s = g_mod_sym(m, (g_sym){i});
        if (s->kind != G_SK_FUNC) continue;
        CHECK(g_mod_rgn(m, (g_region){s->body})->kind == G_RK_FUNC);
        CHECK(g_mod_rgn(m, (g_region){s->body})->parent == G_NONE);
        check_region(m, (g_region){s->body}, &seen);
    }
    CHECK(seen == m->nodes.len);
}

static void test_examples(void) {
    g_mod m;
    ir_examples_build(&m);
    uint32_t funcs = 0;
    for (uint32_t i = 0; i < m.syms.len; i++) funcs += g_mod_sym(&m, (g_sym){i})->kind == G_SK_FUNC;
    CHECK(funcs == 12);
    check_module(&m);
    g_mod_free(&m);
}

/* ---- the same build twice gives the same data ------------------------------------------- */

static void dump(const g_mod *m, g_sink *s) {
    for (uint32_t i = 0; i < m->nodes.len; i++) {
        const g_nodeinfo *n = g_mod_node(m, (g_node){i});
        const uint32_t f[] = {n->op, n->sub, n->ty, n->flags, n->args, n->nargs, n->res, n->nres,
                              n->aux, n->sub_rgn, n->nsub, n->rgn, n->prev, n->next, n->loc};
        for (unsigned k = 0; k < sizeof f / sizeof f[0]; k++) { g_put_u64(s, f[k]); g_put(s, " "); }
        g_put(s, "\n");
    }
    for (uint32_t i = 0; i < m->vals.len; i++) {
        const g_valinfo *v = g_mod_val(m, (g_val){i});
        g_put_u64(s, v->ty); g_put(s, " "); g_put_u64(s, v->def); g_put(s, " ");
        g_put_u64(s, v->at); g_put(s, " "); g_put_u64(s, v->idx); g_put(s, "\n");
    }
    for (uint32_t i = 0; i < m->rgns.len; i++) {
        const g_regioninfo *r = g_mod_rgn(m, (g_region){i});
        const uint32_t f[] = {r->kind, r->params, r->nparams, r->first, r->last, r->parent};
        for (unsigned k = 0; k < sizeof f / sizeof f[0]; k++) { g_put_u64(s, f[k]); g_put(s, " "); }
        g_put(s, "\n");
    }
    for (uint32_t i = 0; i < m->args.len; i++) { g_put_u64(s, *(const uint32_t *)g_vec_at(&m->args, i)); g_put(s, " "); }
    for (uint32_t i = 0; i < m->consts.len; i++) {
        g_put_u64(s, g_mod_const(m, i)->lo); g_put(s, ":"); g_put_u64(s, g_mod_const(m, i)->hi); g_put(s, " ");
    }
    for (uint32_t i = 0; i < m->syms.len; i++) { g_put(s, g_mod_sym(m, (g_sym){i})->name); g_put(s, " "); }
}

static void test_same_twice(void) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink s1, s2;
    g_memsink_init(&s1, &a);
    g_memsink_init(&s2, &a);
    g_mod m1, m2;
    ir_examples_build(&m1);
    ir_examples_build(&m2);
    dump(&m1, &s1.sink);
    dump(&m2, &s2.sink);
    OK(g_sink_err(&s1.sink));
    CHECK(s1.len > 1000 && s1.len == s2.len && memcmp(s1.data, s2.data, s1.len) == 0);
    g_mod_free(&m1);
    g_mod_free(&m2);
    g_arena_free(&a);
}

static g_ftype ft_of(g_mod *m, const g_ty *p, uint32_t np, const g_ty *r, uint32_t nr) {
    g_ftype f = {G_NONE};
    OK(g_mod_ftype(m, p, np, r, nr, &f));
    return f;
}

/* ---- refusals --------------------------------------------------------------------------- */

static void test_refusals(void) {
    g_mod m;
    CHECK(g_mod_init(&m, 16) == G_ERR_INVALID_ARG);
    OK(g_mod_init(&m, 64));
    g_ty p[] = {G_TY_I64, G_TY_ST}, r[] = {G_TY_I64, G_TY_ST};
    g_ftype ft = ft_of(&m, p, 2, r, 2);
    g_ty bad[] = {G_TY_NONE};
    g_ftype ftb;
    CHECK(g_mod_ftype(&m, bad, 1, nullptr, 0, &ftb) == G_ERR_INVALID_ARG);
    g_sym s, s2; g_region body, body2;
    OK(g_mod_func(&m, "f", 1, ft, &s, &body));
    CHECK(g_mod_func(&m, "f", 1, ft, &s2, &body2) == G_ERR_INVALID_ARG);   /* same name */
    CHECK(g_mod_extern(&m, "f", 1, ft, 0, nullptr, &s2) == G_ERR_INVALID_ARG);
    { /* extensions: copied (the caller's array may go), out of range refused, all none kept as null */
        uint8_t ext[4] = {G_EXT_SIGN, G_EXT_NONE, G_EXT_ZERO, G_EXT_NONE};
        g_sym se;
        CHECK(g_mod_extern(&m, "x1", 2, ft, 0, (const uint8_t[]){0, 0, G_EXT_COUNT, 0}, &se) == G_ERR_INVALID_ARG);
        OK(g_mod_extern(&m, "x2", 2, ft, 0, ext, &se));
        ext[0] = G_EXT_NONE;
        const g_syminfo *si = g_mod_sym(&m, se);
        CHECK(si->ext != nullptr && si->ext[0] == G_EXT_SIGN && si->ext[2] == G_EXT_ZERO && si->ext[3] == G_EXT_NONE);
        OK(g_mod_extern(&m, "x3", 2, ft, 0, (const uint8_t[]){0, 0, 0, 0}, &se));
        CHECK(g_mod_sym(&m, se)->ext == nullptr);
    }
    CHECK(g_mod_func(&m, "", 0, ft, &s2, &body2) == G_ERR_INVALID_ARG);
    CHECK(g_mod_func(&m, "g", 1, (g_ftype){99}, &s2, &body2) == G_ERR_INVALID_ARG);
    CHECK(g_mod_data(&m, "d", 1, 3, "x", 1, &s2) == G_ERR_INVALID_ARG);    /* align 3 */
    g_sym found; OK(g_mod_find_sym(&m, "f", 1, &found)); CHECK(found.i == s.i);
    g_trap t, t2;
    OK(g_mod_trap(&m, 5, "x", 1, 1, &t));
    CHECK(g_mod_trap(&m, 5, "y", 1, 1, &t2) == G_ERR_INVALID_ARG);         /* same code */

    g_b b;
    g_b_init(&b, &m, body);
    g_val x = g_region_param(&m, body, 0), st = g_region_param(&m, body, 1), v, v2, so;
    uint32_t nodes0 = m.nodes.len;
    g_val two[] = {x, x}, one[] = {x};
    g_ty i64 = G_TY_I64;
    CHECK(g_b_op(&b, G_ADD, 0, 0, one, 1, &i64, 1, 0, nullptr) == G_ERR_INVALID_ARG); /* arity */
    CHECK(g_b_op(&b, G_ADD, 0, 0, two, 2, nullptr, 0, 0, nullptr) == G_ERR_INVALID_ARG); /* results */
    CHECK(g_b_op(&b, G_ADD, 0, G_NF_NT, two, 2, &i64, 1, 0, nullptr) == G_ERR_INVALID_ARG); /* no .nt */
    CHECK(g_b_op(&b, G_ADD, 3, 0, two, 2, &i64, 1, 0, nullptr) == G_ERR_INVALID_ARG); /* stray sub */
    CHECK(g_b_op(&b, G_ADD, 0, G_NF_VOLATILE, two, 2, &i64, 1, 0, nullptr) == G_ERR_INVALID_ARG);
    CHECK(g_b_op(&b, G_ADD, 0, G_NF_CABI, two, 2, &i64, 1, 0, nullptr) == G_ERR_INVALID_ARG);
    { /* structs, pabi, calli.c */
        g_sfield fl[] = {{0, G_TY_I32, 1}, {4, G_TY_F32, 2}};
        g_struct st_id, sf;
        OK(g_mod_struct(&m, "S1", 2, 12, 4, fl, 2, &st_id));
        OK(g_mod_find_struct(&m, "S1", 2, &sf));
        CHECK(sf.i == st_id.i);
        CHECK(g_mod_struct(&m, "S1", 2, 12, 4, fl, 2, &sf) == G_ERR_INVALID_ARG); /* dup struct */
        CHECK(g_mod_struct(&m, "f", 1, 12, 4, fl, 2, &sf) == G_ERR_INVALID_ARG);  /* collides with func */
        CHECK(g_mod_func(&m, "S1", 2, ft, &s2, &body2) == G_ERR_INVALID_ARG);     /* collides with struct */
        CHECK(g_mod_data(&m, "S1", 2, 4, "x", 1, &s2) == G_ERR_INVALID_ARG);      /* collides with struct */
        g_pabi bad_ext[] = {{G_EXT_SIGN, G_PABI_NONE, G_NONE}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
        CHECK(g_mod_sym_pabi(&m, s, bad_ext) == G_ERR_INVALID_ARG); /* ext not allowed on sym pabi */
        g_pabi bad_kind[] = {{G_EXT_NONE, G_PABI_COUNT, G_NONE}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
        CHECK(g_mod_sym_pabi(&m, s, bad_kind) == G_ERR_INVALID_ARG);
        g_pabi ok_pa[] = {{G_EXT_NONE, G_PABI_BYVAL, st_id.i}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
        OK(g_mod_sym_pabi(&m, s, ok_pa));
        ok_pa[0].st = 999;
        CHECK(g_mod_sym(&m, s)->pabi != nullptr && g_mod_sym(&m, s)->pabi[0].st == st_id.i);
        g_pabi none_pa[] = {{G_EXT_NONE, G_PABI_NONE, G_NONE}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
        OK(g_mod_sym_pabi(&m, s, none_pa));
        CHECK(g_mod_sym(&m, s)->pabi == nullptr);
        g_ty pt[] = {G_TY_PTR, G_TY_I8, G_TY_ST}, rt[] = {G_TY_ST};
        g_pabi cp[] = {{G_EXT_NONE, G_PABI_SRET, st_id.i}, {G_EXT_SIGN, G_PABI_NONE, G_NONE}, {G_EXT_NONE, G_PABI_NONE, G_NONE}};
        g_ftype cft;
        CHECK(g_mod_ftype_pabi(&m, pt, 3, rt, 1, (const g_pabi[]){{G_EXT_COUNT, 0, G_NONE}, {0}, {0}}, &cft) == G_ERR_INVALID_ARG);
        OK(g_mod_ftype_pabi(&m, pt, 3, rt, 1, cp, &cft));
        CHECK(g_mod_ftypeinfo(&m, cft)->pabi != nullptr && g_mod_ftypeinfo(&m, cft)->pabi[1].ext == G_EXT_SIGN);
        g_val fnv, ptrv, i8v;
        g_node cn;
        OK(g_b_symaddr(&b, s, &fnv));
        OK(g_b_slot(&b, 12, 4, st, &ptrv, &so));
        OK(g_b_iconst(&b, G_TY_I8, 5, 0, &i8v));
        OK(g_b_calli_c(&b, cft, fnv, (const g_val[]){ptrv, i8v, so}, 3, &cn));
        CHECK((g_mod_node(&m, cn)->flags & G_NF_CABI) != 0);
        st = g_node_result(&m, cn, 0);
        nodes0 = m.nodes.len;
    }
    CHECK(g_b_op(&b, G_IF, 0, 0, one, 1, nullptr, 0, 0, nullptr) == G_ERR_INVALID_ARG); /* region op */
    g_val badv[] = {x, (g_val){12345}};
    CHECK(g_b_op(&b, G_ADD, 0, 0, badv, 2, &i64, 1, 0, nullptr) == G_ERR_INVALID_ARG);
    CHECK(g_b_divst(&b, G_DIV_S, x, x, x, &v, &so) == G_ERR_INVALID_ARG);  /* st not a token */
    CHECK(g_b_divst(&b, G_ADD, x, x, st, &v, &so) == G_ERR_INVALID_ARG);
    CHECK(g_b_iconst(&b, G_TY_I8, 256, 0, &v) == G_ERR_INVALID_ARG);       /* does not fit */
    CHECK(g_b_iconst(&b, G_TY_I64, 1, 1, &v) == G_ERR_INVALID_ARG);        /* hi only for i128 */
    CHECK(g_b_fconst(&b, G_TY_F32, 1ull << 40, &v) == G_ERR_INVALID_ARG);
    CHECK(g_b_load(&b, G_TY_I64, x, 3, st, &v, &so) == G_ERR_INVALID_ARG); /* align */
    CHECK(g_b_slot(&b, 0, 8, st, &v, &so) == G_ERR_INVALID_ARG);
    CHECK(g_b_trapif(&b, x, (g_trap){9}, st, &so) == G_ERR_INVALID_ARG);
    uint64_t dup[] = {1, 1};
    g_node sw; g_region first;
    CHECK(g_b_switch(&b, x, dup, 2, nullptr, 0, &sw, &first) == G_ERR_INVALID_ARG);
    CHECK(m.nodes.len == nodes0); /* nothing appended by a refusal */

    OK(g_b_iconst(&b, G_TY_I128, 1, 1, &v2));
    g_val ret[] = {x, st};
    OK(g_b_return(&b, ret, 2));
    CHECK(g_b_iconst(&b, G_TY_I64, 1, 0, &v) == G_ERR_INVALID_ARG);        /* after the terminator */
    CHECK(g_b_return(&b, ret, 2) == G_ERR_INVALID_ARG);
    g_b_at(&b, (g_region){999});
    CHECK(g_b_iconst(&b, G_TY_I64, 1, 0, &v) == G_ERR_INVALID_ARG);        /* no such region */
    check_module(&m);
    g_mod_free(&m);

    g_ty ty;
    OK(g_ty_by_name("i128", 4, &ty)); CHECK(ty == G_TY_I128);
    CHECK(g_ty_by_name("i9", 2, &ty) == G_ERR_INVALID_ARG);
    CHECK(strcmp(g_ty_name(G_TY_NONE), "?") == 0 && strcmp(g_ty_name(G_TY_PTR), "ptr") == 0);
    CHECK(g_ty_bits(G_TY_PTR, 32) == 32 && g_ty_bits(G_TY_I1, 64) == 1 && g_ty_bits(G_TY_ST, 64) == 0);
}

int main(void) {
    test_examples();
    test_same_twice();
    test_refusals();
    failures += ir_ex_failures;
    printf("ir_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
