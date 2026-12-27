/* The twelve example functions built through the G-IR builder, shared by the tests. */
#include "ir_examples.h"

#include <stdio.h>

int ir_ex_failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            ir_ex_failures++;                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                        \
    } while (0)

#define OK(expr) CHECK((expr) == G_OK)

/* ---- the twelve examples ---------------------------------------------------------------- */

static g_ftype ft_of(g_mod *m, const g_ty *p, uint32_t np, const g_ty *r, uint32_t nr) {
    g_ftype f = {G_NONE};
    OK(g_mod_ftype(m, p, np, r, nr, &f));
    return f;
}

/* 1. The sum loop of the design: load bytes, add with overflow check, trap on overflow. */
static void ex_sum(g_mod *m, g_trap ovf) {
    g_ty p[] = {G_TY_PTR, G_TY_I64, G_TY_ST}, r[] = {G_TY_I64, G_TY_ST};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "sum", 3, ft_of(m, p, 3, r, 2), &s, &body));
    g_b_init(&b, m, body);
    g_val ptr = g_region_param(m, body, 0), n = g_region_param(m, body, 1), st = g_region_param(m, body, 2);
    g_val zero, one;
    OK(g_b_iconst(&b, G_TY_I64, 0, 0, &zero));
    OK(g_b_iconst(&b, G_TY_I64, 1, 0, &one));
    g_node loop; g_region lb;
    g_val init[] = {zero, zero, st};
    OK(g_b_loop(&b, init, 3, r, 2, &loop, &lb));
    g_b_at(&b, lb);
    g_val i = g_region_param(m, lb, 0), acc = g_region_param(m, lb, 1), s1 = g_region_param(m, lb, 2);
    g_val done; OK(g_b_icmp(&b, G_ICMP_UGE, i, n, &done));
    g_node ifn; g_region th, el;
    OK(g_b_if(&b, done, nullptr, 0, &ifn, &th, &el));
    g_b_at(&b, th);
    g_val out[] = {acc, s1};
    OK(g_b_exit(&b, 1, out, 2));
    g_b_at(&b, el);
    OK(g_b_exit(&b, 0, nullptr, 0));
    g_b_at(&b, lb);
    g_val q, byte, s2, w, t, o, s4, i2;
    g_val pa[] = {ptr, i};
    OK(g_b_pure(&b, G_PTRADD, pa, 2, &q));
    OK(g_b_load(&b, G_TY_I8, q, 1, s1, &byte, &s2));
    OK(g_b_conv(&b, G_ZEXT, byte, G_TY_I64, &w));
    OK(g_b_ovf(&b, G_ADDO_U, acc, w, &t, &o));
    OK(g_b_trapif(&b, o, ovf, s2, &s4));
    g_val ia[] = {i, one};
    OK(g_b_pure(&b, G_ADD, ia, 2, &i2));
    g_val nx[] = {i2, t, s4};
    OK(g_b_next(&b, nx, 3));
    g_b_at(&b, body);
    g_val ret[] = {g_node_result(m, loop, 0), g_node_result(m, loop, 1)};
    OK(g_b_return(&b, ret, 2));
}

/* 2. Constants and arithmetic. */
static void ex_arith(g_mod *m) {
    g_ty r[] = {G_TY_I32};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "arith", 5, ft_of(m, nullptr, 0, r, 1), &s, &body));
    g_b_init(&b, m, body);
    g_val x, y, z, w;
    OK(g_b_iconst(&b, G_TY_I32, 40, 0, &x));
    OK(g_b_iconst(&b, G_TY_I32, 2, 0, &y));
    g_val a[] = {x, y};
    OK(g_b_pure(&b, G_ADD, a, 2, &z));
    g_val c[] = {z, y};
    OK(g_b_pure(&b, G_SHL, c, 2, &w));
    OK(g_b_return(&b, &w, 1));
}

/* 3. Division in its trapping form threads the state token. */
static void ex_div(g_mod *m) {
    g_ty p[] = {G_TY_I64, G_TY_I64, G_TY_ST}, r[] = {G_TY_I64, G_TY_ST};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "div", 3, ft_of(m, p, 3, r, 2), &s, &body));
    g_b_init(&b, m, body);
    g_val q, st;
    OK(g_b_divst(&b, G_DIV_S, g_region_param(m, body, 0), g_region_param(m, body, 1),
                 g_region_param(m, body, 2), &q, &st));
    g_val ret[] = {q, st};
    OK(g_b_return(&b, ret, 2));
}

/* 4. Division in its `.nt` form is pure: no state token. */
static void ex_div_nt(g_mod *m) {
    g_ty p[] = {G_TY_I64}, r[] = {G_TY_I64};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "half", 4, ft_of(m, p, 1, r, 1), &s, &body));
    g_b_init(&b, m, body);
    g_val two, q;
    OK(g_b_iconst(&b, G_TY_I64, 2, 0, &two));
    OK(g_b_divnt(&b, G_DIV_U, g_region_param(m, body, 0), two, &q));
    CHECK(g_mod_node(m, (g_node){g_mod_val(m, q)->at})->flags == G_NF_NT);
    OK(g_b_return(&b, &q, 1));
}

/* 5. if / else, each side yielding a value. */
static void ex_max(g_mod *m) {
    g_ty p[] = {G_TY_I32, G_TY_I32}, r[] = {G_TY_I32};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "max", 3, ft_of(m, p, 2, r, 1), &s, &body));
    g_b_init(&b, m, body);
    g_val x = g_region_param(m, body, 0), y = g_region_param(m, body, 1), c;
    OK(g_b_icmp(&b, G_ICMP_SGT, x, y, &c));
    g_node ifn; g_region th, el;
    OK(g_b_if(&b, c, r, 1, &ifn, &th, &el));
    g_b_at(&b, th); OK(g_b_exit(&b, 0, &x, 1));
    g_b_at(&b, el); OK(g_b_exit(&b, 0, &y, 1));
    g_b_at(&b, body);
    g_val v = g_node_result(m, ifn, 0);
    OK(g_b_return(&b, &v, 1));
}

/* 6. switch over three cases and a default. */
static void ex_switch(g_mod *m) {
    g_ty p[] = {G_TY_I8}, r[] = {G_TY_I32};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "pick", 4, ft_of(m, p, 1, r, 1), &s, &body));
    g_b_init(&b, m, body);
    uint64_t cases[] = {1, 2, 7};
    g_node sw; g_region first;
    OK(g_b_switch(&b, g_region_param(m, body, 0), cases, 3, r, 1, &sw, &first));
    CHECK(g_mod_node(m, sw)->nsub == 4);
    for (uint32_t k = 0; k < 4; k++) {
        g_b_at(&b, (g_region){first.i + k});
        g_val v;
        OK(g_b_iconst(&b, G_TY_I32, 10 * (k + 1), 0, &v));
        OK(g_b_exit(&b, 0, &v, 1));
    }
    CHECK(g_mod_const(m, g_mod_node(m, sw)->aux + 2)->lo == 7);
    g_b_at(&b, body);
    g_val v = g_node_result(m, sw, 0);
    OK(g_b_return(&b, &v, 1));
}

/* 7. block: two paths meet, one leaving early. */
static void ex_block(g_mod *m) {
    g_ty p[] = {G_TY_I1}, r[] = {G_TY_I64};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "meet", 4, ft_of(m, p, 1, r, 1), &s, &body));
    g_b_init(&b, m, body);
    g_node blk; g_region br;
    OK(g_b_block(&b, r, 1, &blk, &br));
    g_b_at(&b, br);
    g_node ifn; g_region th, el;
    OK(g_b_if(&b, g_region_param(m, body, 0), nullptr, 0, &ifn, &th, &el));
    g_b_at(&b, th);
    g_val a; OK(g_b_iconst(&b, G_TY_I64, 1, 0, &a));
    OK(g_b_exit(&b, 1, &a, 1)); /* leaves the block */
    g_b_at(&b, el); OK(g_b_exit(&b, 0, nullptr, 0));
    g_b_at(&b, br);
    g_val c; OK(g_b_iconst(&b, G_TY_I64, 2, 0, &c));
    OK(g_b_exit(&b, 0, &c, 1));
    g_b_at(&b, body);
    g_val v = g_node_result(m, blk, 0);
    OK(g_b_return(&b, &v, 1));
}

/* 8. A slot: store, then load. */
static void ex_slot(g_mod *m) {
    g_ty p[] = {G_TY_I64, G_TY_ST}, r[] = {G_TY_I64, G_TY_ST};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "via_slot", 8, ft_of(m, p, 2, r, 2), &s, &body));
    g_b_init(&b, m, body);
    g_val ptr, s1, s2, v, s3;
    OK(g_b_slot(&b, 16, 8, g_region_param(m, body, 1), &ptr, &s1));
    OK(g_b_store(&b, ptr, g_region_param(m, body, 0), 8, s1, &s2));
    OK(g_b_load(&b, G_TY_I64, ptr, 8, s2, &v, &s3));
    const g_nodeinfo *sl = g_mod_node(m, (g_node){g_mod_val(m, ptr)->at});
    CHECK(g_mod_const(m, sl->aux)->lo == 16 && g_mod_const(m, sl->aux)->hi == 8);
    g_val ret[] = {v, s3};
    OK(g_b_return(&b, ret, 2));
}

/* 9. Calls: direct to an extern, indirect through its address. */
static void ex_calls(g_mod *m) {
    g_ty cp[] = {G_TY_I32, G_TY_ST}, cr[] = {G_TY_I32, G_TY_ST};
    g_ftype cft = ft_of(m, cp, 2, cr, 2);
    g_sym ext, s; g_region body; g_b b;
    OK(g_mod_extern(m, "abs", 3, cft, 0, nullptr, &ext));
    OK(g_mod_func(m, "calls", 5, cft, &s, &body));
    g_b_init(&b, m, body);
    g_node c1, c2;
    g_val a1[] = {g_region_param(m, body, 0), g_region_param(m, body, 1)};
    OK(g_b_call(&b, ext, a1, 2, &c1));
    g_val fn; OK(g_b_symaddr(&b, ext, &fn));
    g_val a2[] = {g_node_result(m, c1, 0), g_node_result(m, c1, 1)};
    OK(g_b_calli(&b, cft, fn, a2, 2, &c2));
    CHECK(g_mod_node(m, c2)->nargs == 3);
    g_val ret[] = {g_node_result(m, c2, 0), g_node_result(m, c2, 1)};
    OK(g_b_return(&b, ret, 2));
}

/* 10. Atomics: fetch-add, compare-and-swap, a fence. */
static void ex_atomics(g_mod *m) {
    g_ty p[] = {G_TY_PTR, G_TY_ST}, r[] = {G_TY_I64, G_TY_ST};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "atom", 4, ft_of(m, p, 2, r, 2), &s, &body));
    g_b_init(&b, m, body);
    g_val ptr = g_region_param(m, body, 0), one, zero;
    OK(g_b_iconst(&b, G_TY_I64, 1, 0, &one));
    OK(g_b_iconst(&b, G_TY_I64, 0, 0, &zero));
    g_node rmw, cas, fence;
    g_val a1[] = {ptr, one, g_region_param(m, body, 1)};
    g_ty r1[] = {G_TY_I64, G_TY_ST};
    OK(g_b_op(&b, G_ARMW, g_rmw_sub(G_RMW_ADD, G_ORDER_SEQ_CST), 0, a1, 3, r1, 2, 0, &rmw));
    g_val a2[] = {ptr, zero, one, g_node_result(m, rmw, 1)};
    g_ty r2[] = {G_TY_I64, G_TY_I1, G_TY_ST};
    OK(g_b_op(&b, G_ACAS, G_ORDER_ACQ_REL, 0, a2, 4, r2, 3, 0, &cas));
    g_val a3[] = {g_node_result(m, cas, 2)};
    g_ty r3[] = {G_TY_ST};
    OK(g_b_op(&b, G_FENCE, G_ORDER_SEQ_CST, 0, a3, 1, r3, 1, 0, &fence));
    g_val ret[] = {g_node_result(m, rmw, 0), g_node_result(m, fence, 0)};
    OK(g_b_return(&b, ret, 2));
}

/* 11. Floating point, and the trapping float-to-integer conversion. */
static void ex_float(g_mod *m) {
    g_ty p[] = {G_TY_F64, G_TY_ST}, r[] = {G_TY_I32, G_TY_ST};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "fl", 2, ft_of(m, p, 2, r, 2), &s, &body));
    g_b_init(&b, m, body);
    g_val x = g_region_param(m, body, 0), h, y, z, lt, i, st;
    OK(g_b_fconst(&b, G_TY_F64, 0x3FE0000000000000ull, &h)); /* 0.5 */
    g_val a[] = {x, h};
    OK(g_b_pure(&b, G_FMUL, a, 2, &y));
    OK(g_b_pure(&b, G_FSQRT, &y, 1, &z));
    OK(g_b_fcmp(&b, G_FCMP_OLT, z, h, &lt));
    g_val sel; OK(g_b_select(&b, lt, h, z, &sel));
    OK(g_b_fcvt(&b, G_FCVT_S, sel, G_TY_I32, g_region_param(m, body, 1), &i, &st));
    g_val ret[] = {i, st};
    OK(g_b_return(&b, ret, 2));
}

/* 12. A tail call to itself, and a trap. */
static void ex_tail(g_mod *m, g_trap neg) {
    g_ty p[] = {G_TY_I64, G_TY_ST}, r[] = {G_TY_I64, G_TY_ST};
    g_sym s; g_region body; g_b b;
    OK(g_mod_func(m, "down", 4, ft_of(m, p, 2, r, 2), &s, &body));
    g_b_init(&b, m, body);
    uint32_t loc; OK(g_mod_loc(m, "down.gir", 8, 3, &loc));
    g_b_set_loc(&b, loc);
    g_val n = g_region_param(m, body, 0), st = g_region_param(m, body, 1), zero, one, isz, isneg;
    OK(g_b_iconst(&b, G_TY_I64, 0, 0, &zero));
    OK(g_b_iconst(&b, G_TY_I64, 1, 0, &one));
    OK(g_b_icmp(&b, G_ICMP_SLT, n, zero, &isneg));
    g_node i1; g_region t1, e1;
    OK(g_b_if(&b, isneg, nullptr, 0, &i1, &t1, &e1));
    g_b_at(&b, t1); OK(g_b_trap(&b, neg, st));
    g_b_at(&b, e1); OK(g_b_exit(&b, 0, nullptr, 0));
    g_b_at(&b, body);
    OK(g_b_icmp(&b, G_ICMP_EQ, n, zero, &isz));
    g_node i2; g_region t2, e2;
    OK(g_b_if(&b, isz, nullptr, 0, &i2, &t2, &e2));
    g_b_at(&b, t2);
    g_val ret[] = {zero, st};
    OK(g_b_return(&b, ret, 2));
    g_b_at(&b, e2); OK(g_b_exit(&b, 0, nullptr, 0));
    g_b_at(&b, body);
    g_val a[] = {n, one}, m1;
    OK(g_b_pure(&b, G_SUB, a, 2, &m1));
    g_val args[] = {m1, st};
    OK(g_b_tailcall(&b, s, args, 2));
    CHECK(g_mod_node(m, (g_node){g_mod_rgn(m, body)->last})->loc == loc);
}

void ir_examples_build(g_mod *m) {
    OK(g_mod_init(m, 64));
    g_trap ovf, neg;
    OK(g_mod_trap(m, 1, "integer overflow", 16, 101, &ovf));
    OK(g_mod_trap(m, 2, "negative", 8, 102, &neg));
    ex_sum(m, ovf);
    ex_arith(m);
    ex_div(m);
    ex_div_nt(m);
    ex_max(m);
    ex_switch(m);
    ex_block(m);
    ex_slot(m);
    ex_calls(m);
    ex_atomics(m);
    ex_float(m);
    ex_tail(m, neg);
}
