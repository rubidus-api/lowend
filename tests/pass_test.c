/* pass_test.c - unit, differential, idempotence, phase-order, and shape tests for g_pass. */
#include "g_pass.h"
#include "g_run.h"
#include "g_gen.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, fails;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        checks++;                                                                        \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "pass_test: FAIL line %d: %s\n", __LINE__, #cond);           \
            fails++;                                                                     \
        }                                                                                \
    } while (0)

/* ---- synthetic passes for pipeline unit tests ------------------------------------------- */

static g_err pass_dec_const(g_mod *m, bool *changed) {
    for (uint32_t k = 0; k < m->consts.len; k++) {
        g_const *c = (g_const *)g_vec_at(&m->consts, k);
        if (c->lo == 2 && c->hi == 0) {
            c->lo = 1;
            *changed = true;
            return G_OK;
        }
    }
    *changed = false;
    return G_OK;
}

static g_err pass_zero_one(g_mod *m, bool *changed) {
    for (uint32_t k = 0; k < m->consts.len; k++) {
        g_const *c = (g_const *)g_vec_at(&m->consts, k);
        if (c->lo == 1 && c->hi == 0) {
            c->lo = 0;
            *changed = true;
            return G_OK;
        }
    }
    *changed = false;
    return G_OK;
}

static g_err pass_flip(g_mod *m, bool *changed) {
    if (m->consts.len == 0) { *changed = false; return G_OK; }
    g_const *c = (g_const *)g_vec_at(&m->consts, 0);
    c->lo ^= 1;
    *changed = true;
    return G_OK;
}

static g_err pass_break_ir(g_mod *m, bool *changed) {
    if (m->vals.len > 0) {
        g_valinfo *v = (g_valinfo *)g_vec_at(&m->vals, 0);
        v->ty = G_TY_ST;
        *changed = true;
    }
    return G_OK;
}

static g_err pass_err(g_mod *m, bool *changed) {
    (void)m;
    *changed = false;
    return G_ERR_INVALID_ARG;
}

/* ---- helpers ---------------------------------------------------------------------------- */

static bool load_text(g_mod *m, const char *src) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink d;
    g_memsink_init(&d, &a);
    g_err e = g_parse_mod(m, src, strlen(src), &d.sink);
    bool ok = e == G_OK && g_verify(m, &d.sink, nullptr) == G_OK;
    if (!ok && d.len) fprintf(stderr, "pass_test: parse/verify diag:\n%.*s\n", (int)d.len, d.data);
    g_arena_free(&a);
    return ok;
}

static char *print_mod_str(const g_mod *m, size_t *out_len) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink s;
    g_memsink_init(&s, &a);
    if (g_print_mod(m, &s.sink) != G_OK) {
        g_arena_free(&a);
        return nullptr;
    }
    char *copy = malloc(s.len + 1);
    if (!copy) { g_arena_free(&a); return nullptr; }
    if (s.len) memcpy(copy, s.data, s.len);
    copy[s.len] = '\0';
    if (out_len) *out_len = s.len;
    g_arena_free(&a);
    return copy;
}

static uint32_t count_op_in_rgn(const g_mod *m, uint32_t rg, g_op target) {
    uint32_t c = 0;
    const g_regioninfo *ri = g_mod_rgn(m, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        if ((g_op)ni->op == target) c++;
        for (uint32_t k = 0; k < ni->nsub; k++) c += count_op_in_rgn(m, ni->sub_rgn + k, target);
    }
    return c;
}

static uint32_t count_op(const g_mod *m, g_op target) {
    uint32_t c = 0;
    for (uint32_t s = 0; s < m->syms.len; s++) {
        const g_syminfo *si = g_mod_sym(m, (g_sym){s});
        if (si->kind == G_SK_FUNC) c += count_op_in_rgn(m, si->body, target);
    }
    return c;
}

static bool is_nan_f32(uint64_t b) { uint32_t x = (uint32_t)b; return ((x >> 23) & 0xffu) == 0xffu && (x & 0x7fffffu) != 0; }
static bool is_nan_f64(uint64_t b) { return ((b >> 52) & 0x7ffu) == 0x7ffu && (b & 0xfffffffffffffull) != 0; }

static bool word_eq(g_ty ty, g_word a, g_word b) {
    if (ty == G_TY_ST) return true;
    if (ty == G_TY_F32) return (is_nan_f32(a.lo) && is_nan_f32(b.lo)) || (uint32_t)a.lo == (uint32_t)b.lo;
    if (ty == G_TY_F64) return (is_nan_f64(a.lo) && is_nan_f64(b.lo)) || a.lo == b.lo;
    return a.lo == b.lo && a.hi == b.hi;
}

static void run_opt_default(g_mod *m, g_pass_stats *st) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink diag;
    g_memsink_init(&diag, &a);
    g_pass_opts opts = {.opt_level = 1, .verify_each = true};
    g_err e = g_pass_run(m, &opts, &diag.sink, st);
    if (e != G_OK && diag.len) fprintf(stderr, "pass_test: opt diag:\n%.*s\n", (int)diag.len, diag.data);
    CHECK(e == G_OK);
    CHECK(!st->hit_limit);
    g_arena_free(&a);
}

static bool same_runs(const g_mod *a, const g_mod *b, uint64_t seed) {
    g_runner ra, rb;
    if (g_run_init(&ra, a) != G_OK || g_run_init(&rb, b) != G_OK) return false;
    bool ok = true;
    for (uint32_t s = 0; s < a->syms.len && ok; s++) {
        const g_syminfo *si = g_mod_sym(a, (g_sym){s});
        if (si->kind != G_SK_FUNC) continue;
        const g_ftypeinfo *ft = g_mod_ftypeinfo(a, (g_ftype){si->ftype});
        g_word inw[16] = {0}, oa[16] = {0}, ob[16] = {0};
        if (ft->nparams > 16 || ft->nres > 16) continue;
        for (uint32_t trial = 0; trial < 3 && ok; trial++) {
            uint64_t x = seed * 0x9e3779b97f4a7c15ull + s * 131 + trial * 17 + 1;
            for (uint32_t p = 0; p < ft->nparams; p++) {
                x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
                uint64_t v = x * 2685821657736338717ull;
                g_ty pt = g_mod_ftype_param(a, ft, p);
                if (pt == G_TY_ST) inw[p] = (g_word){0, 0};
                else if (pt == G_TY_I128) inw[p] = (g_word){v, v ^ 0x55aa55aa55aa55aaull};
                else if (pt == G_TY_F32) inw[p] = (g_word){(uint32_t)(v & 0x3fffffffu), 0};
                else if (pt == G_TY_F64) inw[p] = (g_word){v & 0x3fffffffffffffffull, 0};
                else {
                    unsigned bits = g_ty_bits(pt, a->ptr_bits);
                    if (bits < 64) v &= (1ull << bits) - 1ull;
                    inw[p] = (g_word){v, 0};
                }
            }
            g_run_out ea, eb;
            g_run_limits lim = {200000, 0, 0};
            g_err r1 = g_run_call(&ra, (g_sym){s}, inw, ft->nparams, oa, ft->nres, &lim, &ea);
            g_err r2 = g_run_call(&rb, (g_sym){s}, inw, ft->nparams, ob, ft->nres, &lim, &eb);
            if (r1 != r2 || ea.end != eb.end) { ok = false; break; }
            if (ea.end == G_RUN_TRAPPED) {
                if (ea.trap != eb.trap) ok = false;
            } else if (ea.end == G_RUN_RETURNED) {
                for (uint32_t r = 0; r < ft->nres; r++)
                    if (!word_eq(g_mod_ftype_result(a, ft, r), oa[r], ob[r])) ok = false;
            }
        }
    }
    g_run_free(&ra);
    g_run_free(&rb);
    return ok;
}

/* ---- tests ------------------------------------------------------------------------------ */

static void test_pipeline_basics(void) {
    static const char src[] =
        "gir 1 ptrbits=64\n\n"
        "func @f() -> (i64) {\n"
        "  %0: i64 = const 2\n"
        "  return %0\n"
        "}\n";
    CHECK(!g_pass_known("no_such_pass"));
    CHECK(!g_pass_known(nullptr));
    CHECK(g_pass_known("aegraph"));
    CHECK(g_pass_known("mem"));
    CHECK(g_pass_known("inline"));

    {
        g_mod m;
        CHECK(load_text(&m, src));
        const g_pass list[] = {{"flip", false, pass_flip, false}};
        g_pass_opts opts = {.opt_level = 0, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK);
        CHECK(st.rounds == 0 && st.runs == 0 && st.changed_runs == 0 && !st.hit_limit);
        CHECK(((const g_const *)g_vec_at(&m.consts, 0))->lo == 2);
        g_mod_free(&m);
    }
    {
        g_mod m;
        CHECK(load_text(&m, src));
        const g_pass list[] = {{"zero_one", false, pass_zero_one, false}, {"dec_const", false, pass_dec_const, false}};
        g_pass_opts opts = {.opt_level = 1, .max_rounds = 8, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 2, &opts, nullptr, &st) == G_OK);
        CHECK(!st.hit_limit && st.failed_pass == nullptr);
        CHECK(st.rounds == 3 && st.runs == 6 && st.changed_runs == 2);
        CHECK(((const g_const *)g_vec_at(&m.consts, 0))->lo == 0);
        g_mod_free(&m);
    }
    {
        g_mod m;
        CHECK(load_text(&m, src));
        const g_pass list[] = {{"dec_const", false, pass_dec_const, false}, {"zero_one", false, pass_zero_one, true}};
        g_pass_opts opts = {.opt_level = 1, .max_rounds = 8, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 2, &opts, nullptr, &st) == G_OK); /* the second waits for a quiet round */
        CHECK(!st.hit_limit && st.rounds == 3 && st.runs == 5 && st.changed_runs == 2);
        g_mod_free(&m);
    }
    {
        g_mod m;
        CHECK(load_text(&m, src));
        const g_pass list[] = {{"dec_const", false, pass_dec_const, false}, {"zero_one", false, pass_zero_one, false}};
        const char *dis[] = {"zero_one"};
        g_pass_opts opts = {.opt_level = 1, .disabled = dis, .ndisabled = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 2, &opts, nullptr, &st) == G_OK);
        CHECK(!st.hit_limit && st.runs == 2 && st.changed_runs == 1);
        CHECK(((const g_const *)g_vec_at(&m.consts, 0))->lo == 1);
        g_mod_free(&m);
    }
    {
        g_mod m;
        CHECK(load_text(&m, src));
        const g_pass list[] = {{"flip", false, pass_flip, false}};
        g_pass_opts opts = {.opt_level = 1, .max_rounds = 3, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK);
        CHECK(st.hit_limit && st.rounds == 3 && st.runs == 3 && st.changed_runs == 3);
        g_mod_free(&m);
    }
    {
        g_mod m; /* a pass that runs once is not asked again; the next one waits for it as for any other */
        CHECK(load_text(&m, src));
        const g_pass list[] = {{"flip", false, pass_flip, G_PASS_ONCE}, {"again", false, pass_flip, G_PASS_ONCE}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 2, &opts, nullptr, &st) == G_OK);
        CHECK(!st.hit_limit && st.rounds == 3 && st.runs == 2 && st.changed_runs == 2);
        g_mod_free(&m);
    }
    {
        g_mod m;
        CHECK(load_text(&m, src));
        g_arena a; g_arena_init(&a, 0);
        g_memsink diag; g_memsink_init(&diag, &a);
        const g_pass list[] = {{"break_ir", false, pass_break_ir, false}, {"dec_const", false, pass_dec_const, false}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 2, &opts, &diag.sink, &st) == G_ERR_VERIFY);
        CHECK(st.failed_pass && strcmp(st.failed_pass, "break_ir") == 0);
        CHECK(st.runs == 1 && diag.len > 0);
        g_arena_free(&a);
        g_mod_free(&m);
    }
    {
        g_mod m;
        CHECK(load_text(&m, src));
        const g_pass list[] = {{"err", false, pass_err, false}};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, nullptr, nullptr, &st) == G_ERR_INVALID_ARG);
        CHECK(st.failed_pass && strcmp(st.failed_pass, "err") == 0);
        g_mod_free(&m);
    }
}

static void test_shapes_and_invariance(void) {
    /* 1. Five equivalent 9 KiB sret shapes must converge to identical canonical G-IR. */
    static const char *const shapes[5] = {
        "gir 1 ptrbits=64\nstruct @Big9K { 0: i64(1152) } size=9216 align=8\n"
        "func @s(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {\n"
        "  %sz: i64 = const 9216\n  %t: ptr, $s1 = slot $s size=9216 align=8\n"
        "  $s2 = store %t, %val, $s1 align=8\n  $s3 = memcpy %out, %t, %sz, $s2\n  return $s3\n}\n",
        "gir 1 ptrbits=64\nstruct @Big9K { 0: i64(1152) } size=9216 align=8\n"
        "func @s(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {\n"
        "  %sz: i64 = const 9216\n  %z8: i8 = const 0\n  %t: ptr, $s1 = slot $s size=9216 align=8\n"
        "  $s2 = memset %t, %z8, %sz, $s1\n  $s3 = store %t, %val, $s2 align=8\n"
        "  $s4 = memcpy %out, %t, %sz, $s3\n  return $s4\n}\n",
        "gir 1 ptrbits=64\nstruct @Big9K { 0: i64(1152) } size=9216 align=8\n"
        "func @s(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {\n"
        "  %sz: i64 = const 9216\n  %t1: ptr, $s1 = slot $s size=9216 align=8\n"
        "  $s2 = store %t1, %val, $s1 align=8\n  %t2: ptr, $s3 = slot $s2 size=9216 align=8\n"
        "  $s4 = memcpy %t2, %t1, %sz, $s3\n  $s5 = memcpy %out, %t2, %sz, $s4\n  return $s5\n}\n",
        "gir 1 ptrbits=64\nstruct @Big9K { 0: i64(1152) } size=9216 align=8\n"
        "func @s(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {\n"
        "  %sz: i64 = const 9216\n  %d: i64 = const 777\n  %t: ptr, $s1 = slot $s size=9216 align=8\n"
        "  $s2 = store %t, %d, $s1 align=8\n  $s3 = store %t, %val, $s2 align=8\n"
        "  $s4 = memcpy %out, %t, %sz, $s3\n  return $s4\n}\n",
        "gir 1 ptrbits=64\nstruct @Big9K { 0: i64(1152) } size=9216 align=8\n"
        "func @s(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {\n"
        "  %sz: i64 = const 9216\n  %z64: i64 = const 0\n  %off: i64 = const 8\n"
        "  %t: ptr, $s1 = slot $s size=9216 align=8\n  %p8: ptr = ptradd %t, %off\n"
        "  $s2 = store %p8, %z64, $s1 align=8\n  $s3 = store %t, %val, $s2 align=8\n"
        "  $s4 = memcpy %out, %t, %sz, $s3\n  return $s4\n}\n",
    };
    char *canon0 = nullptr;
    for (int i = 0; i < 5; i++) {
        g_mod m;
        CHECK(load_text(&m, shapes[i]));
        g_pass_stats st;
        run_opt_default(&m, &st);
        CHECK(count_op(&m, G_SLOT) == 0);
        CHECK(count_op(&m, G_MEMCPY) == 0);
        CHECK(count_op(&m, G_MEMSET) == 1); /* partial init MUST keep memset 0 */
        char *txt = print_mod_str(&m, nullptr);
        CHECK(txt != nullptr);
        if (i == 0) canon0 = txt;
        else { CHECK(strcmp(canon0, txt) == 0); free(txt); }
        /* Reverse pass order must converge identically */
        g_mod mr;
        CHECK(load_text(&mr, shapes[i]));
        const g_pass rev[] = {{"divc", false, g_pass_div, false}, {"checks", true, g_pass_checks, false}, {"loads", false, g_pass_loads, false}, {"mem", false, g_pass_mem, false}, {"aegraph", false, g_pass_aegraph, false}, {"merge", false, g_pass_merge, false}, {"inline", false, g_pass_inline, G_PASS_SETTLED}, {"apart", false, g_pass_apart, G_PASS_SETTLED}, {"sets", false, g_pass_sets, G_PASS_SETTLED}, {"order", true, g_pass_order, G_PASS_SETTLED}, {"skip", false, g_pass_skip, G_PASS_SETTLED}, {"walk", false, g_pass_walk, G_PASS_ASIDE}, {"literal", false, g_pass_literal, G_PASS_SETTLED}, {"strength", false, g_pass_strength, G_PASS_SETTLED}, {"count", false, g_pass_count, G_PASS_SETTLED}, {"fill", false, g_pass_fill, G_PASS_SETTLED}, {"short", false, g_pass_short, G_PASS_LAST}, {"ask", false, g_pass_ask, G_PASS_ONCE}, {"late", false, g_pass_late, G_PASS_AFTER}, {"facts", false, g_pass_facts, G_PASS_LAST}};
        g_pass_opts ro = {.opt_level = 1, .verify_each = true};
        CHECK(g_pass_run_list(&mr, rev, sizeof rev / sizeof rev[0], &ro, nullptr, &st) == G_OK && !st.hit_limit);
        char *rtxt = print_mod_str(&mr, nullptr);
        CHECK(rtxt && strcmp(canon0, rtxt) == 0);
        free(rtxt);
        g_mod_free(&mr);
        g_mod_free(&m);
    }
    free(canon0);

    /* 2. sub(x, x) -> 0 and mul(x, 8) -> shl(x, 3) (catches aegraph mutants #1 and #3). */
    {
        static const char src[] =
            "gir 1 ptrbits=64\n"
            "func @alg(%x: i64) -> (i64) {\n"
            "  %c8: i64 = const 8\n"
            "  %z: i64 = sub %x, %x\n"
            "  %m: i64 = mul %x, %c8\n"
            "  %r: i64 = add %m, %z\n"
            "  return %r\n"
            "}\n";
        g_mod m, orig;
        CHECK(load_text(&orig, src));
        CHECK(load_text(&m, src));
        g_pass_stats st;
        run_opt_default(&m, &st);
        CHECK(same_runs(&orig, &m, 42));
        CHECK(count_op(&m, G_SUB) == 0);
        CHECK(count_op(&m, G_MUL) == 0);
        CHECK(count_op(&m, G_SHL) == 1);
        g_mod_free(&orig);
        g_mod_free(&m);
    }

    /* 3. .nt op inside guarded `if` inside `loop` MUST stay inside `if` (catches aegraph mutant #2). */
    {
        static const char src[] =
            "gir 1 ptrbits=64\n"
            "func @guard_nt(%x: i64, %y: i64, %n: i64) -> (i64) {\n"
            "  %z: i64 = const 0\n"
            "  %one: i64 = const 1\n"
            "  %ok: i1 = icmp.ne %y, %z\n"
            "  %r: i64 = loop (%i: i64 = %z, %acc: i64 = %z) {\n"
            "    %done: i1 = icmp.uge %i, %n\n"
            "    if %done {\n"
            "      exit 1, %acc\n"
            "    } else {\n"
            "      yield\n"
            "    }\n"
            "    %v: i64 = if %ok {\n"
            "      %q: i64 = div.u.nt %x, %y\n"
            "      yield %q\n"
            "    } else {\n"
            "      yield %z\n"
            "    }\n"
            "    %acc2: i64 = add %acc, %v\n"
            "    %i2: i64 = add %i, %one\n"
            "    next %i2, %acc2\n"
            "  }\n"
            "  return %r\n"
            "}\n";
        g_mod m, orig;
        CHECK(load_text(&orig, src));
        CHECK(load_text(&m, src));
        g_pass_stats st;
        run_opt_default(&m, &st);
        CHECK(same_runs(&orig, &m, 7));
        /* Must still live inside the `then` sub-region, not func body */
        uint32_t body = g_mod_sym(&m, (g_sym){0})->body;
        bool nt_in_body = false;
        const g_regioninfo *ri = g_mod_rgn(&m, (g_region){body});
        for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(&m, (g_node){n})->next)
            if ((g_op)g_mod_node(&m, (g_node){n})->op == G_DIV_U) nt_in_body = true;
        CHECK(!nt_in_body);
        g_runner gr;
        CHECK(g_run_init(&gr, &m) == G_OK);
        g_word inw[3] = {{10, 0}, {0, 0}, {3, 0}}, outw[1] = {{99, 0}};
        g_run_out go;
        g_run_limits lim = {1000, 0, 0};
        CHECK(g_run_call(&gr, (g_sym){0}, inw, 3, outw, 1, &lim, &go) == G_OK &&
              go.end == G_RUN_RETURNED && outw[0].lo == 0);
        g_run_free(&gr);
        g_mod_free(&orig);
        g_mod_free(&m);
    }

    /* 4. Escaped slot passed to a callee MUST NOT be promoted or eliminated (catches mem mutant #4). */
    {
        static const char src[] =
            "gir 1 ptrbits=64\n"
            "func @bump(%p: ptr, $s) -> (st) {\n"
            "  %c7: i64 = const 7\n"
            "  $s1 = store %p, %c7, $s align=8\n"
            "  return $s1\n"
            "}\n"
            "func @caller($s) -> (i64, st) {\n"
            "  %p: ptr, $s1 = slot $s size=8 align=8\n"
            "  $s2 = call @bump(%p, $s1)\n"
            "  %v: i64, $s3 = load %p, $s2 align=8\n"
            "  return %v, $s3\n"
            "}\n";
        g_mod m, orig;
        CHECK(load_text(&orig, src));
        CHECK(load_text(&m, src));
        g_pass_stats st;
        static const char *const off[] = {"inline"}; /* the callee stays one: the slot really escapes */
        const g_pass_opts opts = {.opt_level = 1, .disabled = off, .ndisabled = 1, .verify_each = true};
        CHECK(g_pass_run(&m, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        CHECK(count_op(&m, G_SLOT) == 1);
        CHECK(same_runs(&orig, &m, 1));
        g_runner gr;
        CHECK(g_run_init(&gr, &m) == G_OK);
        g_sym cs;
        CHECK(g_mod_find_sym(&m, "caller", 6, &cs) == G_OK);
        g_word inw[1] = {{0, 0}}, outw[2] = {{0, 0}, {0, 0}};
        g_run_out go;
        g_run_limits lim = {1000, 0, 0};
        CHECK(g_run_call(&gr, cs, inw, 1, outw, 2, &lim, &go) == G_OK &&
              go.end == G_RUN_RETURNED && outw[0].lo == 7);
        g_run_free(&gr);
        g_mod_free(&orig);
        g_mod_free(&m);
    }

    /* 5. memcpy -> slot load forwarding MUST stop at an intervening store (catches mem mutant #6). */
    {
        static const char src[] =
            "gir 1 ptrbits=64\n"
            "func @mc_inv($s) -> (i64, st) {\n"
            "  %sz: i64 = const 8\n"
            "  %a: i64 = const 11\n"
            "  %b: i64 = const 22\n"
            "  %src: ptr, $s1 = slot $s size=8 align=8\n"
            "  $s2 = store %src, %a, $s1 align=8\n"
            "  %dst: ptr, $s3 = slot $s2 size=8 align=8\n"
            "  $s4 = memcpy %dst, %src, %sz, $s3\n"
            "  $s5 = store %src, %b, $s4 align=8\n"
            "  %v: i64, $s6 = load %dst, $s5 align=8\n"
            "  return %v, $s6\n"
            "}\n";
        g_mod m;
        CHECK(load_text(&m, src));
        g_pass_stats st;
        run_opt_default(&m, &st);
        g_runner gr;
        CHECK(g_run_init(&gr, &m) == G_OK);
        g_word inw[1] = {{0, 0}}, outw[2] = {{0, 0}, {0, 0}};
        g_run_out go;
        g_run_limits lim = {1000, 0, 0};
        CHECK(g_run_call(&gr, (g_sym){0}, inw, 1, outw, 2, &lim, &go) == G_OK &&
              go.end == G_RUN_RETURNED && outw[0].lo == 11);
        g_run_free(&gr);
        g_mod_free(&m);
    }

    /* 6. bm_zeroinit_ow shape: 0 slot, 0 memcpy, ptradd hoisted out of loop. */
    {
        static const char src[] =
            "gir 1 ptrbits=64\n"
            "func @ow(%src: ptr, %n: i64, $s) -> (i64, st) {\n"
            "  %z: i64 = const 0\n  %one: i64 = const 1\n  %sz: i64 = const 256\n  %off: i64 = const 248\n"
            "  %res: i64, $sr = loop (%i: i64 = %z, %acc: i64 = %z, $sl = $s) {\n"
            "    %done: i1 = icmp.uge %i, %n\n"
            "    if %done {\n      exit 1, %acc, $sl\n    } else {\n      yield\n    }\n"
            "    %buf: ptr, $s1 = slot $sl size=256 align=8\n"
            "    $s2 = memcpy %buf, %src, %sz, $s1\n"
            "    %w0: i64, $s3 = load %buf, $s2 align=8\n"
            "    %pl: ptr = ptradd %buf, %off\n"
            "    %w1: i64, $s4 = load %pl, $s3 align=8\n"
            "    %sum: i64 = add %w0, %w1\n"
            "    %acc2: i64 = add %acc, %sum\n"
            "    %i2: i64 = add %i, %one\n"
            "    next %i2, %acc2, $s4\n"
            "  }\n"
            "  return %res, $sr\n"
            "}\n";
        g_mod m;
        CHECK(load_text(&m, src));
        g_pass_stats st;
        run_opt_default(&m, &st);
        CHECK(count_op(&m, G_SLOT) == 0);
        CHECK(count_op(&m, G_MEMCPY) == 0);
        CHECK(count_op(&m, G_PTRADD) == 1);
        g_mod_free(&m);
    }
}

static void test_fuzz_and_golden(const char *examples_path) {
    uint32_t swaps = 0;
    if (examples_path) {
        FILE *f = fopen(examples_path, "rb");
        CHECK(f != nullptr);
        if (f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            char *buf = malloc((size_t)sz + 1);
            CHECK(buf != nullptr && fread(buf, 1, (size_t)sz, f) == (size_t)sz);
            fclose(f);
            buf[sz] = '\0';
            g_mod orig, m1, m2;
            CHECK(load_text(&orig, buf));
            CHECK(load_text(&m1, buf));
            g_pass_stats st;
            run_opt_default(&m1, &st);
            CHECK(same_runs(&orig, &m1, 99));
            char *t1 = print_mod_str(&m1, nullptr);
            CHECK(t1 != nullptr && load_text(&m2, t1));
            run_opt_default(&m2, &st);
            char *t2 = print_mod_str(&m2, nullptr);
            CHECK(t2 != nullptr && strcmp(t1, t2) == 0);
            free(t1); free(t2); free(buf);
            g_mod_free(&orig); g_mod_free(&m1); g_mod_free(&m2);
        }
    }

    for (uint64_t seed = 1; seed <= 60; seed++) { /* with places */
        const g_gen_opts opts = {.max_funcs = 3, .max_stmts = 8, .max_depth = 3, .swaps = 1};
        g_gen_stats made;
        g_mod orig, m;
        if (g_gen_mod(&orig, seed, &opts, &made) != G_OK) { CHECK(false); break; }
        char *src = print_mod_str(&orig, nullptr);
        CHECK(src != nullptr && load_text(&m, src));
        g_pass_stats st;
        run_opt_default(&m, &st);
        CHECK(same_runs(&orig, &m, seed));
        swaps += made.ops[G_SWAPCTX];
        free(src);
        g_mod_free(&orig); g_mod_free(&m);
    }
    CHECK(swaps > 60);

    for (uint64_t seed = 1; seed <= 280; seed++) { /* the last 80 with 128-bit lanes */
        g_mod orig, m1, m2;
        g_gen_opts opts = {.max_funcs = 3, .max_stmts = 8, .max_depth = 3, .lanes = seed > 200};
        if (g_gen_mod(&orig, seed, &opts, nullptr) != G_OK) { CHECK(false); break; }
        char *src = print_mod_str(&orig, nullptr);
        CHECK(src != nullptr && load_text(&m1, src));
        g_pass_stats st;
        run_opt_default(&m1, &st);
        CHECK(same_runs(&orig, &m1, seed));

        { /* every check that is gone is on record; inlining would copy some */
            static const char *const off[] = {"inline"};
            const g_pass_opts no = {.opt_level = 1, .disabled = off, .ndisabled = 1, .verify_each = true};
            g_mod mc;
            CHECK(load_text(&mc, src) && g_pass_run(&mc, &no, nullptr, &st) == G_OK);
            CHECK(count_op(&orig, G_TRAPIF) == count_op(&mc, G_TRAPIF) + mc.drops.len);
            g_mod_free(&mc);
        }

        char *t1 = print_mod_str(&m1, nullptr);
        CHECK(t1 != nullptr && load_text(&m2, t1));
        run_opt_default(&m2, &st);
        char *t2 = print_mod_str(&m2, nullptr);
        if (!t2 || strcmp(t1, t2) != 0) {
            fprintf(stderr, "pass_test: FAIL idempotence on seed %llu\n", (unsigned long long)seed);
            CHECK(false);
        }
        /* Pass-order invariance */
        {
            g_mod mr;
            CHECK(load_text(&mr, src));
            const g_pass rev[] = {{"divc", false, g_pass_div, false}, {"checks", true, g_pass_checks, false}, {"loads", false, g_pass_loads, false}, {"mem", false, g_pass_mem, false}, {"aegraph", false, g_pass_aegraph, false}, {"merge", false, g_pass_merge, false}, {"inline", false, g_pass_inline, G_PASS_SETTLED}, {"apart", false, g_pass_apart, G_PASS_SETTLED}, {"sets", false, g_pass_sets, G_PASS_SETTLED}, {"order", true, g_pass_order, G_PASS_SETTLED}, {"skip", false, g_pass_skip, G_PASS_SETTLED}, {"walk", false, g_pass_walk, G_PASS_ASIDE}, {"literal", false, g_pass_literal, G_PASS_SETTLED}, {"strength", false, g_pass_strength, G_PASS_SETTLED}, {"count", false, g_pass_count, G_PASS_SETTLED}, {"fill", false, g_pass_fill, G_PASS_SETTLED}, {"short", false, g_pass_short, G_PASS_LAST}, {"ask", false, g_pass_ask, G_PASS_ONCE}, {"late", false, g_pass_late, G_PASS_AFTER}, {"facts", false, g_pass_facts, G_PASS_LAST}};
            g_pass_opts ro = {.opt_level = 1, .verify_each = true};
            CHECK(g_pass_run_list(&mr, rev, sizeof rev / sizeof rev[0], &ro, nullptr, &st) == G_OK && !st.hit_limit);
            char *tr = print_mod_str(&mr, nullptr);
            if (!tr || strcmp(t1, tr) != 0) {
                fprintf(stderr, "pass_test: FAIL order invariance on seed %llu\n", (unsigned long long)seed);
                CHECK(false);
            }
            free(tr);
            g_mod_free(&mr);
        }
        free(src); free(t1); free(t2);
        g_mod_free(&orig); g_mod_free(&m1); g_mod_free(&m2);
    }
}

/* ---- the same text or not --------------------------------------------------------------- */

static bool same_text(const g_mod *a, const g_mod *b) {
    char *x = print_mod_str(a, nullptr), *y = print_mod_str(b, nullptr);
    CHECK(x != nullptr && y != nullptr);
    const bool same = x && y && strcmp(x, y) == 0;
    free(x), free(y);
    return same;
}

/* Changes one thing of the module, whatever becomes of it as a program: every number stays in range. */
static void change_one(g_mod *m, uint64_t *r) {
#define PICK(n) (*r = *r * 6364136223846793005u + 1442695040888963407u, (uint32_t)((*r >> 33) % (n)))
    g_nodeinfo *n = g_mod_node(m, (g_node){PICK(m->nodes.len)});
    const uint32_t k = PICK(256);
    switch (PICK(17)) {
    case 0: n->sub ^= 1; break;
    case 1: n->flags ^= (uint8_t)(1u << (k % 3)); break;
    case 2: if (n->nargs) *(uint32_t *)g_vec_at(&m->args, n->args + k % n->nargs) = PICK(m->vals.len); break;
    case 3: if (n->nargs > 1) n->nargs--; break;
    case 4: if (n->next != G_NONE) n->next = g_mod_node(m, (g_node){n->next})->next; break;
    case 5: if (m->consts.len) ((g_const *)g_vec_at(&m->consts, PICK(m->consts.len)))->lo ^= 1ull << (k % 64); break;
    case 6: if (m->consts.len) ((g_const *)g_vec_at(&m->consts, PICK(m->consts.len)))->hi ^= 1; break;
    case 7: if (n->nres) g_mod_val(m, (g_val){n->res + k % n->nres})->ty = (uint8_t)(1 + k % (G_TY_COUNT - 1)); break;
    case 8: if (n->op == G_LOAD || n->op == G_STORE) n->aux *= 2; else if (n->op == G_CONST) n->aux = PICK(m->consts.len); break;
    case 9: n->loc = m->locs.len ? PICK(m->locs.len) : G_NONE; break;
    case 10: if (m->locs.len) ((g_locinfo *)g_vec_at(&m->locs, PICK(m->locs.len)))->line ^= 1; break;
    case 11: if (m->traps.len) g_mod_trapinfo(m, (g_trap){PICK(m->traps.len)})->exit_value ^= 1; break;
    case 12: { g_syminfo *s = g_mod_sym(m, (g_sym){PICK(m->syms.len)}); if (s->kind == G_SK_FUNC) s->exported ^= 1; else if (s->kind == G_SK_DATA) s->align *= 2; break; }
    case 13: if (n->nsub) { g_regioninfo *g = g_mod_rgn(m, (g_region){n->sub_rgn}); if (g->nparams) g_mod_val(m, (g_val){g->params})->ty = G_TY_F32; } break;
    case 14: if (m->structs.len) g_mod_structinfo(m, (g_struct){PICK(m->structs.len)})->align *= 2; break;
    case 15: if (m->facts.len) ((g_factinfo *)g_vec_at(&m->facts, PICK(m->facts.len)))->cert ^= 1; break;
    case 16: if (n->ty == G_TY_I32 && n->op == G_CONST) n->ty = G_TY_I16; break;
    }
#undef PICK
}

/* g_pass_same_text says what the two texts say, for one module numbered in two ways and for one with something changed. */
static void test_same(const char *examples_path) {
    char *golden = nullptr;
    FILE *f = examples_path ? fopen(examples_path, "rb") : nullptr;
    if (f) {
        golden = calloc(1, 1 << 20);
        CHECK(golden != nullptr && fread(golden, 1, (1 << 20) - 1, f) > 0 && feof(f));
        fclose(f);
    }
    uint64_t r = 7;
    uint32_t same = 0, other = 0;
    for (uint64_t seed = 0; seed <= 60; seed++) {
        g_mod m, o;
        const g_gen_opts opts = {.max_funcs = 3, .max_stmts = 6, .max_depth = 3, .lanes = seed > 40};
        if (seed == 0 && !golden) continue;
        if (seed == 0) CHECK(load_text(&m, golden));
        else CHECK(g_gen_mod(&m, seed, &opts, nullptr) == G_OK);
        if (seed % 2 == 1) { g_pass_stats st; run_opt_default(&m, &st); }
        char *text = print_mod_str(&m, nullptr);
        bool yes = false;
        CHECK(text != nullptr && load_text(&o, text));
        CHECK(g_pass_same_text(&m, &o, &yes) == G_OK && yes);
        g_mod_free(&m);
        for (uint32_t k = 0; k < (seed ? 60u : 600u); k++) {
            g_mod c;
            if (!load_text(&c, text)) { CHECK(false); break; }
            change_one(&c, &r);
            const bool want = same_text(&o, &c);
            CHECK(g_pass_same_text(&o, &c, &yes) == G_OK);
            if (yes != want) fprintf(stderr, "pass_test: same text: seed %llu, change %u: %d, want %d\n", (unsigned long long)seed, k, yes, want);
            CHECK(yes == want);
            CHECK(g_pass_same_text(&c, &o, &yes) == G_OK && yes == want);
            want ? same++ : other++;
            g_mod_free(&c);
        }
        free(text);
        g_mod_free(&o);
    }
    CHECK(same > 100 && other > 1000);
    free(golden);
    { /* a value of the function before has no name in the next one, and is not the same as the one that has */
        g_mod m, o;
        static const char two[] = "gir 1 ptrbits=64\nfunc @a(%0: i64, $1) -> (i64, st) {\n  return %0, $1\n}\nfunc @b(%0: i64, $1) -> (i64, st) {\n  return %0, $1\n}\n";
        CHECK(load_text(&m, two) && load_text(&o, two));
        const g_regioninfo *a = g_mod_rgn(&m, (g_region){g_mod_sym(&m, (g_sym){0})->body}), *b = g_mod_rgn(&m, (g_region){g_mod_sym(&m, (g_sym){1})->body});
        *(uint32_t *)g_vec_at(&m.args, g_mod_node(&m, (g_node){b->first})->args) = a->params;
        char *text = print_mod_str(&m, nullptr);
        bool yes = true;
        CHECK(text != nullptr && strstr(text, "return %?") != nullptr);
        CHECK(g_pass_same_text(&m, &o, &yes) == G_OK && !yes);
        free(text);
        g_mod_free(&m), g_mod_free(&o);
    }
}

/* A function is rewritten alike wherever it stands: its numbers begin elsewhere, others lie around them. */
static void test_place_in_module(void) {
    for (uint64_t seed = 300; seed < 340; seed++) {
        g_mod m;
        const g_gen_opts opts = {.max_funcs = 1, .max_stmts = 8, .max_depth = 3};
        CHECK(g_gen_mod(&m, seed, &opts, nullptr) == G_OK);
        char *text = print_mod_str(&m, nullptr);
        g_mod_free(&m);
        const char *at = text ? strstr(text, "func @") : nullptr;
        CHECK(at != nullptr);
        if (!at) { free(text); continue; }
        const char *paren = strchr(at, '(');
        const size_t head = (size_t)(at - text), len = strlen(text);
        char *all = calloc(1, len * 3 + 64), *w = all;
        w += sprintf(w, "%.*s", (int)head, text);
        for (int k = 0; k < 3; k++) w += sprintf(w, "func @w%d%s\n", k, paren);
        const g_pass_opts no_inline = {.opt_level = 1, .disabled = (const char *const[]){"inline"}, .ndisabled = 1, .verify_each = true};
        CHECK(load_text(&m, all) && g_pass_run(&m, &no_inline, nullptr, nullptr) == G_OK);
        char *out = print_mod_str(&m, nullptr);
        const char *body[3] = {nullptr, nullptr, nullptr};
        size_t blen[3] = {0, 0, 0};
        for (int k = 0; k < 3 && out; k++) {
            char name[16];
            snprintf(name, sizeof name, "func @w%d(", k);
            const char *b = strstr(out, name);
            if (!b) continue;
            body[k] = b + strlen(name);
            const char *end = strstr(body[k], "\n}\n");
            blen[k] = end ? (size_t)(end - body[k]) : 0;
        }
        CHECK(blen[0] > 0 && blen[0] == blen[1] && blen[0] == blen[2] && memcmp(body[0], body[1], blen[0]) == 0 && memcmp(body[0], body[2], blen[0]) == 0);
        free(out), free(all), free(text);
        g_mod_free(&m);
    }
    { /* mem looks into every region of the function, the first by number and the last: a dead store goes from both arms */
        g_mod m;
        static const char arms[] =
            "gir 1 ptrbits=64\nfunc @f(%c: i1, %x: i64, %i: i64, $s) -> (i64, st) {\n  %o: ptr, $a = slot $s size=16 align=8\n"
            "  %p: ptr = ptradd %o, %i\n"
            "  $b = if %c {\n    $1 = store %o, %i, $a align=8\n    $2 = store %o, %x, $1 align=8\n    yield $2\n"
            "  } else {\n    $3 = store %o, %i, $a align=8\n    $4 = store %o, %x, $3 align=8\n    yield $4\n  }\n"
            "  %r: i64, $e = load %p, $b align=1\n  return %r, $e\n}\n";
        bool changed = false;
        CHECK(load_text(&m, arms) && g_pass_mem(&m, &changed) == G_OK && changed);
        char *out = print_mod_str(&m, nullptr);
        const char *other = out ? strstr(out, "else") : nullptr;
        uint32_t first = 0, last = 0;
        for (const char *q = out; other && (q = strstr(q, "= store ")) != nullptr; q++) q < other ? first++ : last++;
        CHECK(first == 1 && last == 1);
        free(out);
        g_mod_free(&m);
    }
}

/* ---- inline ----------------------------------------------------------------------------- */

static uint32_t op_in(const g_mod *m, const char *fn, g_op op) {
    g_sym s;
    if (g_mod_find_sym(m, fn, strlen(fn), &s) != G_OK) return G_NONE;
    return count_op_in_rgn(m, g_mod_sym(m, s)->body, op);
}

static uint64_t run1(const g_mod *m, const char *fn, uint64_t a, uint64_t b) {
    g_runner r;
    g_sym s;
    if (g_run_init(&r, m) != G_OK) return ~0ull;
    uint64_t v = ~0ull;
    if (g_mod_find_sym(m, fn, strlen(fn), &s) == G_OK) {
        uint32_t np = g_mod_ftypeinfo(m, (g_ftype){g_mod_sym(m, s)->ftype})->nparams;
        g_word in[3] = {{a, 0}, {b, 0}, {0, 0}}, out[2] = {{0, 0}, {0, 0}};
        g_run_out o;
        g_run_limits lim = {100000, 0, 0};
        if (g_run_call(&r, s, in, np, out, 2, &lim, &o) == G_OK && o.end == G_RUN_RETURNED) v = out[0].lo;
    }
    g_run_free(&r);
    return v;
}

/* Runs only the inline pass, until it has nothing more to do. */
static void inline_only(g_mod *m) {
    const g_pass list[] = {{"inline", false, g_pass_inline, true}};
    g_pass_opts opts = {.opt_level = 1, .verify_each = true};
    g_pass_stats st;
    CHECK(g_pass_run_list(m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
}

static void test_inline(void) {
    { /* returns inside regions, a tail call where no tail is, a tail call at a tail */
        static const char src[] =
            "gir 1 ptrbits=64\n"
            "func @pick(%x: i64, %y: i64, $s) -> (i64, st) {\n"
            "  %lt: i1 = icmp.ult %x, %y\n"
            "  $r = if %lt {\n    block {\n      return %x, $s\n    }\n    trap $s code=1\n  } else {\n    yield $s\n  }\n"
            "  %d: i64 = sub %x, %y\n  return %d, $r\n}\n"
            "func @via(%x: i64, %y: i64, $s) -> (i64, st) {\n"
            "  %c: i64 = const 100\n  %z: i64 = add %x, %c\n  tailcall @pick(%y, %z, $s)\n}\n"
            "func @top(%x: i64, %y: i64, $s) -> (i64, st) {\n"
            "  %a: i64, $t = call @via(%x, %y, $s)\n  %b: i64, $u = call @pick(%x, %a, $t)\n"
            "  tailcall @pick(%b, %y, $u)\n}\n";
        char text[2048];
        snprintf(text, sizeof text, "gir 1 ptrbits=64\ntrap 1 \"never\" exit=1\n%s", src + strlen("gir 1 ptrbits=64\n"));
        g_mod orig, m;
        CHECK(load_text(&orig, text) && load_text(&m, text));
        inline_only(&m);
        CHECK(op_in(&m, "top", G_CALL) == 0 && op_in(&m, "top", G_TAILCALL) == 0);
        for (uint64_t a = 0; a < 300; a += 37)
            for (uint64_t b = 0; b < 300; b += 23) CHECK(run1(&orig, "top", a, b) == run1(&m, "top", a, b));
        CHECK(same_runs(&orig, &m, 5));
        g_mod_free(&orig);
        g_mod_free(&m);
    }
    { /* recursion: a function on a cycle is not copied into itself without end */
        static const char src[] =
            "gir 1 ptrbits=64\n"
            "func @even(%n: i64, $s) -> (i64, st) {\n"
            "  %z: i64 = const 0\n  %o: i64 = const 1\n  %e: i1 = icmp.eq %n, %z\n"
            "  $r = if %e {\n    return %o, $s\n  } else {\n    yield $s\n  }\n"
            "  %m: i64 = sub %n, %o\n  %v: i64, $t = call @odd(%m, $r)\n  return %v, $t\n}\n"
            "func @odd(%n: i64, $s) -> (i64, st) {\n"
            "  %z: i64 = const 0\n  %o: i64 = const 1\n  %e: i1 = icmp.eq %n, %z\n"
            "  $r = if %e {\n    return %z, $s\n  } else {\n    yield $s\n  }\n"
            "  %m: i64 = sub %n, %o\n  tailcall @even(%m, $r)\n}\n"
            "func @down(%n: i64, $s) -> (i64, st) {\n"
            "  %z: i64 = const 0\n  %o: i64 = const 1\n  %e: i1 = icmp.eq %n, %z\n"
            "  $r = if %e {\n    return %z, $s\n  } else {\n    yield $s\n  }\n"
            "  %m: i64 = sub %n, %o\n  %v: i64, $t = call @down(%m, $r)\n  %w: i64 = add %v, %o\n  return %w, $t\n}\n"
            "func @use(%n: i64, $s) -> (i64, st) {\n"
            "  %a: i64, $t = call @even(%n, $s)\n  %b: i64, $u = call @down(%n, $t)\n"
            "  %c: i64 = add %a, %b\n  return %c, $u\n}\n";
        g_mod orig, m;
        CHECK(load_text(&orig, src) && load_text(&m, src));
        g_pass_stats st;
        run_opt_default(&m, &st);
        for (uint64_t n = 0; n < 12; n++) CHECK(run1(&m, "use", n, 0) == n + (n % 2 == 0) && run1(&orig, "use", n, 0) == n + (n % 2 == 0));
        CHECK(op_in(&m, "down", G_CALL) == 1);
        CHECK(op_in(&m, "even", G_CALL) + op_in(&m, "even", G_TAILCALL) == 1);
        g_mod_free(&orig);
        g_mod_free(&m);
    }
    { /* a slot in the callee starts at zero each time the copy runs; a large one stays out, and
         a caller with a large one keeps its tail call; a byval callee keeps its own copy */
        static const char src[] =
            "gir 1 ptrbits=64\nstruct @P { 0: i64 } size=8 align=8\n"
            "func @fresh(%x: i64, $s) -> (i64, st) {\n"
            "  %p: ptr, $a = slot $s size=16 align=8\n  %o: i64, $b = load %p, $a align=8\n"
            "  $c = store %p, %x, $b align=8\n  return %o, $c\n}\n"
            "func @large(%x: i64, $s) -> (i64, st) {\n"
            "  %p: ptr, $a = slot $s size=4096 align=8\n  $b = store %p, %x, $a align=8 volatile\n"
            "  return %x, $b\n}\n"
            "func @own(%p: ptr byval @P, $s) -> (i64, st) cabi {\n"
            "  %o: i64 = const 1\n  $a = store %p, %o, $s align=8\n  return %o, $a\n}\n"
            "func @loop(%n: i64, $s) -> (i64, st) {\n"
            "  %z: i64 = const 0\n  %o: i64 = const 1\n  %k: i64 = const 7\n"
            "  %r: i64, $r = loop (%i: i64 = %z, %a: i64 = %z, $l = $s) {\n"
            "    %d: i1 = icmp.uge %i, %n\n    if %d {\n      exit 1, %a, $l\n    } else {\n      yield\n    }\n"
            "    %v: i64, $m = call @fresh(%k, $l)\n    %b: i64 = add %a, %v\n    %j: i64 = add %i, %o\n"
            "    next %j, %b, $m\n  }\n  return %r, $r\n}\n"
            "func @tail(%n: i64, $s) -> (i64, st) {\n"
            "  %p: ptr, $a = slot $s size=4096 align=8\n  $b = store %p, %n, $a align=8 volatile\n"
            "  tailcall @fresh(%n, $b)\n}\n"
            "func @keeps(%n: i64, $s) -> (i64, st) {\n"
            "  %p: ptr, $a = slot $s size=8 align=8\n  $b = store %p, %n, $a align=8\n"
            "  %x: i64, $c = call @own(%p, $b)\n  %y: i64, $d = load %p, $c align=8\n"
            "  %w: i64, $e = call @large(%y, $d)\n  return %w, $e\n}\n";
        g_mod m;
        CHECK(load_text(&m, src));
        inline_only(&m);
        CHECK(op_in(&m, "loop", G_CALL) == 0 && op_in(&m, "loop", G_SLOT) == 1);
        CHECK(run1(&m, "loop", 5, 0) == 0);
        CHECK(op_in(&m, "tail", G_TAILCALL) == 1);
        CHECK(op_in(&m, "keeps", G_CALL) == 2);
        CHECK(run1(&m, "keeps", 42, 0) == 42);
        g_mod_free(&m);
    }
    { /* regions stay within G_MAX_DEPTH, and a caller stops growing */
        size_t cap = 200000, n = 0;
        char *t = malloc(cap);
        CHECK(t != nullptr);
        if (!t) return;
        const char *const name[2] = {"in", "out"};
        n += (size_t)snprintf(t + n, cap - n, "gir 1 ptrbits=64\n");
        for (int f = 0; f < 2; f++) { /* 10 blocks around a return, then 250 around a call */
            const int deep = f == 0 ? 10 : 250;
            n += (size_t)snprintf(t + n, cap - n, "func @%s($s) -> (st) {\n", name[f]);
            for (int k = 0; k < deep; k++) n += (size_t)snprintf(t + n, cap - n, "$b%d = block {\n", k);
            n += (size_t)snprintf(t + n, cap - n, f == 0 ? "return $s\n" : "$c = call @leaf($s)\n$d = call @in($c)\nyield $d\n");
            for (int k = deep - 1; k >= 0; k--)
                n += (size_t)snprintf(t + n, cap - n, k > 0 ? "}\nyield $b%d\n" : "}\nreturn $b%d\n", k);
            n += (size_t)snprintf(t + n, cap - n, "}\n");
        }
        n += (size_t)snprintf(t + n, cap - n, "func @leaf($s) -> (st) {\n  $a = fence.seq_cst $s\n  return $a\n}\n");
        n += (size_t)snprintf(t + n, cap - n, "func @wide(%%p: ptr, $s0) -> (st) {\n");
        for (int k = 0; k < 400; k++) n += (size_t)snprintf(t + n, cap - n, "  $s%d = call @ten(%%p, $s%d)\n", k + 1, k);
        n += (size_t)snprintf(t + n, cap - n, "  return $s400\n}\nfunc @ten(%%p: ptr, $s0) -> (st) {\n  %%c: i64 = const 1\n");
        for (int k = 0; k < 9; k++)
            n += (size_t)snprintf(t + n, cap - n, "  $s%d = store %%p, %%c, $s%d align=8 volatile\n", k + 1, k);
        n += (size_t)snprintf(t + n, cap - n, "  return $s9\n}\n");
        g_mod m;
        CHECK(n < cap && load_text(&m, t));
        inline_only(&m);
        CHECK(op_in(&m, "out", G_FENCE) == 1); /* the flat callee is copied, the nested one is not */
        CHECK(op_in(&m, "out", G_CALL) == 1);
        uint32_t left = op_in(&m, "wide", G_CALL);
        CHECK(left > 0 && left < 400);
        g_mod_free(&m);
        free(t);
    }
    for (uint64_t seed = 1; seed <= 200; seed++) { /* shapes no other pass has cleaned */
        g_mod orig, m;
        g_gen_opts opts = {.max_funcs = 6, .max_stmts = 5, .max_depth = 2};
        if (g_gen_mod(&orig, seed, &opts, nullptr) != G_OK) { CHECK(false); break; }
        char *src = print_mod_str(&orig, nullptr);
        CHECK(src != nullptr && load_text(&m, src));
        inline_only(&m);
        CHECK(same_runs(&orig, &m, seed));
        free(src);
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* The "loads" pass alone. Each body reads and writes through %p and %q, which the driver sets
 * at every distance from 8 bytes apart to the same place; `left`: the loads that must remain. */
static void test_loads(void) {
    static const struct { const char *what, *body; uint32_t left; } t[] = {
        {"the same place twice", "%a: i64, $1 = load %p, $s align=1\n%b: i64, $2 = load %p, $1 align=1\n", 1},
        {"a write through another pointer", "%a: i64, $1 = load %p, $s align=1\n$3 = store %q, %x, $1 align=1\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"what was written", "%a: i64 = const 5\n$1 = store %p, %x, $s align=1\n%b: i64, $2 = load %p, $1 align=1\n", 0},
        {"written, then maybe over it", "%a: i64 = const 5\n$1 = store %p, %x, $s align=1\n$3 = store %q, %a, $1 align=1\n%b: i64, $2 = load %p, $3 align=1\n", 1},
        {"a write 8 bytes on", "%a: i64, $1 = load %p, $s align=1\n%r: ptr = ptradd %p, %c8\n$3 = store %r, %x, $1 align=1\n%b: i64, $2 = load %p, $3 align=1\n", 1},
        {"a write 7 bytes on", "%a: i64, $1 = load %p, $s align=1\n%r: ptr = ptradd %p, %c7\n$3 = store %r, %x, $1 align=1\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"a write 8 bytes back", "%a: i64, $1 = load %p, $s align=1\n%r: ptr = ptradd %p, %m8\n$3 = store %r, %x, $1 align=1\n%b: i64, $2 = load %p, $3 align=1\n", 1},
        {"a write 7 bytes back", "%a: i64, $1 = load %p, $s align=1\n%r: ptr = ptradd %p, %m7\n$3 = store %r, %x, $1 align=1\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"two ways to one place", "%r: ptr = ptradd %p, %c8\n%a: i64, $1 = load %r, $s align=1\n%t: ptr = ptradd %p, %c7\n%u: ptr = ptradd %t, %one\n%b: i64, $2 = load %u, $1 align=1\n", 1},
        {"another type", "%a: i64, $1 = load %p, $s align=1\n%h: i32, $2 = load %p, $1 align=1\n%b: i64 = zext %h\n", 2},
        {"volatile", "%a: i64, $1 = load %p, $s align=1\n%b: i64, $2 = load %p, $1 align=1 volatile\n", 2},
        {"a volatile write to a place apart", "%a: i64, $1 = load %p, $s align=1\n%r: ptr = ptradd %p, %c8\n$3 = store %r, %x, $1 align=1 volatile\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"memset over the other", "%a: i64, $1 = load %p, $s align=1\n%z: i8 = const 9\n$3 = memset %q, %z, %one, $1\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"memset of an unknown length behind it", "%a: i64, $1 = load %p, $s align=1\n%z: i8 = const 9\n%r: ptr = ptradd %p, %m8\n%n: i64 = and %x, %c15\n$3 = memset %r, %z, %n, $1\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"memcpy", "%a: i64, $1 = load %p, $s align=1\n%r: ptr = ptradd %p, %c8\n$3 = memcpy %r, %p, %one, $1\n%b: i64, $2 = load %p, $3 align=1\n", 1},
        {"a call", "%a: i64, $1 = load %p, $s align=1\n$3 = call @touch(%q, $1)\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"a call and a slot of its own", "%o: ptr, $4 = slot $s size=8 align=8\n$1 = store %o, %x, $4 align=8\n$3 = call @touch(%q, $1)\n%b: i64, $5 = load %o, $3 align=8\n$2 = store %q, %b, $5 align=1\n%a: i64 = const 1\n", 0},
        {"a slot of its own and another pointer", "%o: ptr, $4 = slot $s size=8 align=8\n$1 = store %o, %x, $4 align=8\n$3 = store %q, %one, $1 align=1\n%b: i64, $2 = load %o, $3 align=8\n%a: i64 = const 1\n", 0},
        {"a slot whose address got out", "%o: ptr, $4 = slot $s size=16 align=8\n$1 = store %o, %x, $4 align=8\n$3 = call @touch(%o, $1)\n%b: i64, $2 = load %o, $3 align=8\n%a: i64 = const 1\n", 1},
        {"a slot whose address came back", "%o: ptr, $4 = slot $s size=8 align=8\n%r: ptr, $5 = call @same(%o, $4)\n$1 = store %o, %x, $5 align=8\n$3 = store %r, %one, $1 align=8\n%b: i64, $2 = load %o, $3 align=8\n%a: i64 = const 1\n", 1},
        {"a write under a disjoint class", "%a: i64, $1 = load %p, $s align=1 class=1\n%r: ptr = ptradd %q, %c16\n$3 = store %r, %x, $1 align=1 class=2\n%b: i64, $2 = load %p, $3 align=1 class=1\n", 1},
        {"a write under a class nothing is said of", "%a: i64, $1 = load %p, $s align=1 class=1\n$3 = store %q, %x, $1 align=1 class=3\n%b: i64, $2 = load %p, $3 align=1 class=1\n", 2},
        {"a write under its own class", "%a: i64, $1 = load %p, $s align=1 class=1\n$3 = store %q, %x, $1 align=1 class=1\n%b: i64, $2 = load %p, $3 align=1 class=1\n", 2},
        {"a write without a class", "%a: i64, $1 = load %p, $s align=1 class=1\n$3 = store %q, %x, $1 align=1\n%b: i64, $2 = load %p, $3 align=1 class=2\n", 2},
        {"a class learned from the second read", "%a: i64, $1 = load %p, $s align=1\n%e: i64, $4 = load %p, $1 align=1 class=1\n%r: ptr = ptradd %q, %c16\n$3 = store %r, %x, $4 align=1 class=2\n%f: i64, $2 = load %p, $3 align=1\n%b: i64 = add %e, %f\n", 1},
        {"a disjoint write in a loop", "%f: i64, $1 = load %p, $s align=1 class=1\n%k: ptr = ptradd %q, %c16\n%a: i64, $2 = loop (%i: i64 = %zero, %t: i64 = %f, $l = $1) {\n%d: i1 = icmp.uge %i, %c7\nif %d {\nexit 1, %t, $l\n} else {\nyield\n}\n%v: i64, $7 = load %p, $l align=1\n%w: i64 = add %t, %v\n%j: i64 = add %i, %one\n$8 = store %k, %w, $7 align=1 class=2\nnext %j, %w, $8\n}\n%b: i64 = const 1\n", 1},
        {"inside an arm", "%a: i64, $1 = load %p, $s align=1\n%b: i64, $2 = if %odd {\n%v: i64, $7 = load %p, $1 align=1\nyield %v, $7\n} else {\nyield %x, $1\n}\n", 1},
        {"a write in one arm", "%a: i64, $1 = load %p, $s align=1\n$3 = if %odd {\n$7 = store %q, %x, $1 align=1\nyield $7\n} else {\nyield $1\n}\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"no write in either arm", "%a: i64, $1 = load %p, $s align=1\n$3 = if %odd {\n$7 = trapif %never, $1 code=1\nyield $7\n} else {\nyield $1\n}\n%b: i64, $2 = load %p, $3 align=1\n", 1},
        {"learned in one arm only", "%a: i64, $1 = if %odd {\n%v: i64, $7 = load %p, $s align=1\nyield %v, $7\n} else {\nyield %x, $s\n}\n%b: i64, $2 = load %p, $1 align=1\n", 2},
        {"a loop that writes nothing", "%f: i64, $1 = load %p, $s align=1\n%a: i64, $2 = loop (%i: i64 = %zero, %t: i64 = %f, $l = $1) {\n%d: i1 = icmp.uge %i, %c7\nif %d {\nexit 1, %t, $l\n} else {\nyield\n}\n%v: i64, $7 = load %p, $l align=1\n%w: i64 = add %t, %v\n%j: i64 = add %i, %one\nnext %j, %w, $7\n}\n%b: i64 = const 1\n", 1},
        {"a loop that writes later in its body", "%f: i64, $1 = load %p, $s align=1\n%a: i64, $2 = loop (%i: i64 = %zero, %t: i64 = %f, $l = $1) {\n%d: i1 = icmp.uge %i, %c7\nif %d {\nexit 1, %t, $l\n} else {\nyield\n}\n%v: i64, $7 = load %p, $l align=1\n%w: i64 = add %t, %v\n%j: i64 = add %i, %one\n$8 = store %q, %w, $7 align=1\nnext %j, %w, $8\n}\n%b: i64 = const 1\n", 2},
        {"after a loop that writes", "%f: i64, $1 = load %p, $s align=1\n%g: i64, $4 = loop (%i: i64 = %zero, $l = $1) {\n%d: i1 = icmp.uge %i, %c7\nif %d {\nexit 1, %i, $l\n} else {\nyield\n}\n%j: i64 = add %i, %one\n$8 = store %q, %i, $l align=1\nnext %j, $8\n}\n%b: i64, $2 = load %p, $4 align=1\n%a: i64 = add %f, %g\n", 2},
        {"learned in both arms", "$1 = if %odd {\n%v: i64, $7 = load %p, $s align=1\nyield $7\n} else {\n$8 = store %p, %x, $s align=1\nyield $8\n}\n%a: i64 = const 1\n%b: i64, $2 = load %p, $1 align=1\n", 1},
        {"learned in both arms, a write after", "$1 = if %odd {\n%v: i64, $7 = load %p, $s align=1\nyield $7\n} else {\n$8 = store %p, %x, $s align=1\nyield $8\n}\n%a: i64, $3 = load %p, $1 align=1\n$4 = store %q, %one, $3 align=1\n%b: i64, $2 = load %p, $4 align=1\n", 2},
        {"written over in one arm after it was learned", "$1 = if %odd {\n%v: i64, $7 = load %p, $s align=1\n$9 = store %q, %one, $7 align=1\nyield $9\n} else {\n$8 = store %p, %x, $s align=1\nyield $8\n}\n%a: i64 = const 1\n%b: i64, $2 = load %p, $1 align=1\n", 2},
        {"known around and written in one arm", "%a: i64, $5 = load %p, $s align=1\n$1 = if %odd {\n$7 = store %p, %x, $5 align=1\nyield $7\n} else {\nyield $5\n}\n%b: i64, $2 = load %p, $1 align=1\n", 1},
        {"another type in one arm", "$1 = if %odd {\n%v: i64, $7 = load %p, $s align=1\nyield $7\n} else {\n%h: i32, $8 = load %p, $s align=1\nyield $8\n}\n%a: i64 = const 1\n%b: i64, $2 = load %p, $1 align=1\n", 3},
        {"a way out that does not know it", "%a: i64, $1 = block {\nif %odd {\nexit 1, %one, $s\n} else {\nyield\n}\n%v: i64, $7 = load %p, $s align=1\nyield %v, $7\n}\n%b: i64, $2 = load %p, $1 align=1\n", 2},
        {"three ways out, two blocks deep", "%a: i64, $1 = block {\n%e: i64, $5 = block {\nif %odd {\n$7 = store %p, %x, $s align=1\nexit 2, %one, $7\n} else {\nyield\n}\n%v: i64, $8 = load %p, $s align=1\n%y: i1 = icmp.eq %v, %x\nif %y {\nexit 1, %v, $8\n} else {\nyield\n}\n$9 = store %p, %one, $8 align=1\nyield %x, $9\n}\n%w: i64 = add %e, %one\nyield %w, $5\n}\n%b: i64, $2 = load %p, $1 align=1\n", 1},
        {"two results carried past a third", "%r: ptr = ptradd %p, %c8\n%a: i64, $1 = if %odd {\n%v: i64, $7 = load %p, $s align=1\n%u: i64, $8 = load %r, $7 align=1\nyield %v, $8\n} else {\n$9 = store %p, %x, $s align=1\n$10 = store %r, %one, $9 align=1\nyield %x, $10\n}\n%e: i64, $3 = load %r, $1 align=1\n%f: i64, $2 = load %p, $3 align=1\n%b: i64 = sub %e, %f\n", 2},
        {"out of a loop", "%a: i64, $1 = loop (%i: i64 = %zero, $l = $s) {\n%v: i64, $7 = load %p, $l align=1\n%d: i1 = icmp.uge %i, %c7\nif %d {\nexit 1, %i, $7\n} else {\nyield\n}\n%j: i64 = add %i, %one\n$8 = store %q, %j, $7 align=1\nnext %j, $8\n}\n%b: i64, $2 = load %p, $1 align=1\n", 1},
        {"out of a switch", "$1 = switch %bit {\ncase 0 {\n%v: i64, $7 = load %p, $s align=1\nyield $7\n}\ndefault {\n$8 = store %p, %one, $s align=1\nyield $8\n}\n}\n%a: i64 = const 1\n%b: i64, $2 = load %p, $1 align=1\n", 1},
        {"an arm that writes and leaves", "%a: i64, $1 = load %p, $s align=1\n%b: i64, $2 = block {\nif %odd {\n$7 = store %q, %x, $1 align=1\nexit 1, %one, $7\n} else {\nyield\n}\n%v: i64, $8 = load %p, $1 align=1\nyield %v, $8\n}\n", 1},
        {"behind what such an arm left", "%a: i64, $1 = load %p, $s align=1\n$3 = block {\nif %odd {\n$7 = store %q, %x, $1 align=1\nexit 1, $7\n} else {\nyield\n}\nyield $1\n}\n%b: i64, $2 = load %p, $3 align=1\n", 2},
        {"an arm that writes and leaves now and then", "%a: i64, $1 = load %p, $s align=1\n%b: i64, $2 = block {\n$5 = if %odd {\n$7 = store %q, %x, $1 align=1\n%y: i1 = icmp.eq %a, %x\nif %y {\nexit 2, %one, $7\n} else {\nyield\n}\nyield $7\n} else {\nyield $1\n}\n%v: i64, $8 = load %p, $5 align=1\nyield %v, $8\n}\n", 2},
        {"two arms deep, the inner one leaves", "%a: i64, $1 = load %p, $s align=1\n%b: i64, $2 = block {\nif %odd {\n%y: i1 = icmp.eq %a, %x\nif %y {\nyield\n} else {\n$7 = store %q, %x, $1 align=1\nexit 2, %one, $7\n}\nyield\n} else {\nyield\n}\n%v: i64, $8 = load %p, $1 align=1\nyield %v, $8\n}\n", 1},
        {"an arm left for right behind it from a deeper one", "%a: i64, $1 = load %p, $s align=1\n%b: i64, $2 = block {\n$5 = if %odd {\n$7 = store %q, %x, $1 align=1\n%y: i1 = icmp.eq %a, %x\nif %y {\nexit 2, %one, $7\n} else {\nexit 1, $7\n}\ntrap $7 code=1\n} else {\nyield $1\n}\n%v: i64, $8 = load %p, $5 align=1\nyield %v, $8\n}\n", 2},
        {"a loop left with a write", "%f: i64, $1 = load %p, $s align=1\n%g: i64, $4 = loop (%i: i64 = %zero, $l = $1) {\n%d: i1 = icmp.uge %i, %c7\nif %d {\n$8 = store %q, %i, $l align=1\nexit 1, %i, $8\n} else {\nyield\n}\n%j: i64 = add %i, %one\nnext %j, $l\n}\n%b: i64, $2 = load %p, $4 align=1\n%a: i64 = add %f, %g\n", 2},
        {"a loop that writes, left for further out", "%f: i64, $1 = load %p, $s align=1\n%a: i64, $2 = block {\nloop (%i: i64 = %zero, %t: i64 = %f, $l = $1) {\n%v: i64, $7 = load %p, $l align=1\n%w: i64 = add %t, %v\n%d: i1 = icmp.uge %i, %c7\nif %d {\nexit 2, %w, $7\n} else {\nyield\n}\n%j: i64 = add %i, %one\n$8 = store %q, %w, $7 align=1\nnext %j, %w, $8\n}\ntrap $1 code=1\n}\n%b: i64 = const 1\n", 2},
        {"a place of the loop's own", "%a: i64, $1 = loop (%i: ptr = %p, %n: i64 = %zero, $l = $s) {\n%v: i64, $7 = load %i, $l align=1\n%d: i1 = icmp.uge %n, %one\nif %d {\nexit 1, %v, $7\n} else {\nyield\n}\n%m: i64 = add %n, %one\n%j: ptr = ptradd %i, %m\nnext %j, %m, $7\n}\n%b: i64, $2 = load %p, $1 align=1\n", 2},
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"never\" exit=9\ndisjoint 1 2 cert=3\n"
                 "func @touch(%%p: ptr, $s) -> (st) {\n  %%v: i64 = const 77\n  $a = store %%p, %%v, $s align=1\n  return $a\n}\n"
                 "func @same(%%p: ptr, $s) -> (ptr, st) {\n  return %%p, $s\n}\n"
                 "func @f(%%p: ptr, %%q: ptr, %%x: i64, $s) -> (i64, st) {\n"
                 "%%zero: i64 = const 0\n%%one: i64 = const 1\n%%c7: i64 = const 7\n%%c8: i64 = const 8\n%%c15: i64 = const 15\n%%c16: i64 = const 16\n"
                 "%%m7: i64 = const -7\n%%m8: i64 = const -8\n%%bit: i64 = and %%x, %%one\n%%odd: i1 = icmp.eq %%bit, %%one\n"
                 "%%never: i1 = icmp.ult %%x, %%zero\n%s%%three: i64 = const 3\n%%a3: i64 = mul %%a, %%three\n%%r1: i64 = add %%a3, %%b\n"
                 "return %%r1, $2\n}\n"
                 "func @d(%%x: i64, %%k: i64, $s) -> (i64, st) {\n"
                 "  %%o: ptr, $a = slot $s size=48 align=8\n  %%c16: i64 = const 16\n  %%c8: i64 = const 8\n"
                 "  %%i0: i64 = const 0x0102030405060708\n  %%p: ptr = ptradd %%o, %%c16\n  %%h: ptr = ptradd %%o, %%c8\n"
                 "  $b = store %%p, %%i0, $a align=8\n  %%q: ptr = ptradd %%h, %%k\n"
                 "  %%r: i64, $c = call @f(%%p, %%q, %%x, $b)\n"
                 "  %%y: i64, $e = load %%p, $c align=8\n  %%z: i64, $g = load %%h, $e align=8\n"
                 "  %%u: i64 = add %%r, %%y\n  %%w: i64 = xor %%u, %%z\n  return %%w, $g\n}\n", t[k].body);
        g_mod orig, m;
        bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: loads: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"loads", false, g_pass_loads, false}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        uint32_t left = op_in(&m, "f", G_LOAD);
        if (left != t[k].left) fprintf(stderr, "pass_test: loads: %s: %u loads left, want %u\n", t[k].what, left, t[k].left);
        CHECK(left == t[k].left);
        for (uint64_t d = 0; d <= 16; d++)
            for (uint64_t x = 3; x < 5; x++) {
                uint64_t want = run1(&orig, "d", x, d);
                uint64_t got = run1(&m, "d", x, d);
                if (want == ~0ull || got != want) fprintf(stderr, "pass_test: loads: %s: %llu bytes on: %llx, want %llx\n", t[k].what, (unsigned long long)d, (unsigned long long)got, (unsigned long long)want);
                CHECK(want != ~0ull && got == want);
            }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
    { /* a loop without an arm, which only a trap ends: its next round reads what this one wrote */
        static const char text[] =
            "gir 1 ptrbits=64\ntrap 1 \"end\" exit=9\nfunc @f(%p: ptr, %x: i64, $s) -> (st) {\n%one: i64 = const 1\n%a: i64, $1 = load %p, $s align=8\n"
            "loop (%t: i64 = %a, $l = $1) {\n%v: i64, $2 = load %p, $l align=8\n%c: i1 = icmp.uge %v, %x\n$3 = trapif %c, $2 code=1\n"
            "%w: i64 = add %v, %one\n$4 = store %p, %w, $3 align=8\nnext %w, $4\n}\ntrap $1 code=1\n}\n";
        g_mod m;
        bool changed = true;
        CHECK(load_text(&m, text) && g_pass_loads(&m, &changed) == G_OK && !changed && op_in(&m, "f", G_LOAD) == 2);
        g_mod_free(&m);
    }
    { /* more places than are remembered: the oldest is forgotten, the answer stays */
        char text[12000];
        size_t n = (size_t)snprintf(text, sizeof text, "gir 1 ptrbits=64\nfunc @f(%%p: ptr, $s0) -> (i64, st) {\n  %%o: i64 = const 8\n  %%p0: ptr = ptradd %%p, %%o\n");
        for (int i = 0; i < 70; i++)
            n += (size_t)snprintf(text + n, sizeof text - n, "  %%p%d: ptr = ptradd %%p%d, %%o\n  %%v%d: i64, $s%d = load %%p%d, $s%d align=8\n", i + 1, i, i, i + 1, i, i);
        snprintf(text + n, sizeof text - n, "  %%a: i64, $t = load %%p0, $s70 align=8\n  %%b: i64, $u = load %%p69, $t align=8\n  %%c: i64 = add %%a, %%b\n  return %%c, $u\n}\n");
        g_mod m;
        bool changed = false;
        CHECK(load_text(&m, text) && g_pass_loads(&m, &changed) == G_OK && changed && op_in(&m, "f", G_LOAD) == 71);
        g_mod_free(&m);
    }
}

/* How a run of fn(a, b) ends: the value, or a trap's code past every value used here. */
static uint64_t ending(const g_mod *m, const char *fn, uint64_t a, uint64_t b) {
    g_runner r;
    g_sym s;
    if (g_run_init(&r, m) != G_OK) return ~0ull;
    uint64_t v = ~0ull;
    if (g_mod_find_sym(m, fn, strlen(fn), &s) == G_OK) {
        g_word in[3] = {{a, 0}, {b, 0}, {0, 0}}, out[2] = {{0, 0}, {0, 0}};
        g_run_out o;
        g_run_limits lim = {100000, 0, 0};
        if (g_run_call(&r, s, in, 3, out, 2, &lim, &o) == G_OK) {
            if (o.end == G_RUN_RETURNED) v = out[0].lo;
            else if (o.end == G_RUN_TRAPPED && o.trap != G_NONE) v = (1ull << 40) + g_mod_trapinfo(m, (g_trap){o.trap})->code;
        }
    }
    g_run_free(&r);
    return v;
}

/* The "checks" pass alone: %c is 1 for some inputs and 0 for others, %e is another condition.
 * `why`: a letter for each check left out, in the order they go: C constant, P passed, E else. */
static void test_checks(void) {
    static const struct { const char *what, *body, *why; } t[] = {
        {"the same check twice", "$1 = trapif %c, $s code=1\n$2 = trapif %c, $1 code=1\n%r: i64 = const 1\n", "P"},
        {"with another code", "$1 = trapif %c, $s code=1\n$2 = trapif %c, $1 code=2\n%r: i64 = const 1\n", "P"},
        {"another condition", "$1 = trapif %c, $s code=1\n$2 = trapif %e, $1 code=1\n%r: i64 = const 1\n", ""},
        {"the constant 0", "$2 = trapif %no, $s code=1\n%r: i64 = const 1\n", "C"},
        {"the constant 1", "$2 = trapif %yes, $s code=1\n%r: i64 = const 1\n", ""},
        {"inside both arms", "$1 = trapif %c, $s code=1\n$2 = if %e {\n$3 = trapif %c, $1 code=2\nyield $3\n} else {\n$4 = trapif %c, $1 code=2\nyield $4\n}\n%r: i64 = const 1\n", "PP"},
        {"checked in one arm only", "$1 = if %e {\n$3 = trapif %c, $s code=1\nyield $3\n} else {\nyield $s\n}\n$2 = trapif %c, $1 code=2\n%r: i64 = const 1\n", ""},
        {"in the else arm of its own if", "$2 = if %c {\nyield $s\n} else {\n$3 = trapif %c, $s code=1\nyield $3\n}\n%r: i64 = const 1\n", "E"},
        {"in the then arm of its own if", "$2 = if %c {\n$3 = trapif %c, $s code=1\nyield $3\n} else {\nyield $s\n}\n%r: i64 = const 1\n", ""},
        {"after an if that comes back", "$1 = if %c {\nyield $s\n} else {\nyield $s\n}\n$2 = trapif %c, $1 code=1\n%r: i64 = const 1\n", ""},
        {"after an if that returns", "$1 = if %c {\n%q: i64 = const 5\nreturn %q, $s\n} else {\nyield $s\n}\n$2 = trapif %c, $1 code=1\n%r: i64 = const 1\n", "E"},
        {"after an if that comes back from deep inside", "$1 = if %c {\n$3 = block {\n$4 = if %e {\nexit 2, $s\n} else {\nyield $s\n}\nyield $4\n}\ntrap $3 code=2\n} else {\nyield $s\n}\n$2 = trapif %c, $1 code=1\n%r: i64 = const 1\n", ""},
        {"after an if that comes back only from inside a block", "$1 = if %c {\n$3 = block {\nexit 1, $s\n}\ntrap $3 code=2\n} else {\nyield $s\n}\n$2 = trapif %c, $1 code=1\n%r: i64 = const 1\n", ""},
        {"after a block that may leave before the check", "$1 = block {\n$3 = if %e {\nexit 1, $s\n} else {\nyield $s\n}\n$4 = trapif %c, $3 code=1\nyield $4\n}\n$2 = trapif %c, $1 code=2\n%r: i64 = const 1\n", ""},
        {"inside a loop, checked before it", "$1 = trapif %c, $s code=1\n%r: i64, $2 = loop (%i: i64 = %zero, $l = $1) {\n%d: i1 = icmp.uge %i, %three\nif %d {\nexit 1, %i, $l\n} else {\nyield\n}\n$3 = trapif %c, $l code=2\n%j: i64 = add %i, %one\nnext %j, $3\n}\n", "P"},
        {"what a loop leaves by", "%r: i64, $2 = loop (%i: i64 = %zero, $l = $s) {\n%d: i1 = icmp.uge %i, %y\n$3 = if %d {\nexit 1, %i, $l\n} else {\nyield $l\n}\n$4 = trapif %d, $3 code=2\n%j: i64 = add %i, %one\nnext %j, $4\n}\n", "E"},
        {"after a loop that checks", "%q: i64, $1 = loop (%i: i64 = %zero, $l = $s) {\n%d: i1 = icmp.uge %i, %y\nif %d {\nexit 1, %i, $l\n} else {\nyield\n}\n$3 = trapif %c, $l code=1\n%j: i64 = add %i, %one\nnext %j, $3\n}\n$2 = trapif %c, $1 code=2\n%r: i64 = add %q, %one\n", ""},
        {"a fact of what it compares", "fact %x lo=2 hi=9 cert=7\n$2 = trapif %c, $s code=1\n%r: i64 = const 1\n", "F"},
        {"a fact that allows it", "fact %x lo=0 hi=2 cert=7\n$2 = trapif %c, $s code=1\n%r: i64 = const 1\n", ""},
        {"the second of two facts", "fact %x lo=2 hi=9 cert=6\nfact %x lo=0 hi=9 cert=7\n$2 = trapif %c, $s code=1\n%r: i64 = const 1\n", "F"},
        {"a fact of the condition", "fact %c lo=0 hi=0 cert=7\n$2 = trapif %c, $s code=1\n%r: i64 = const 1\n", "F"},
        {"a fact that the condition is 1", "fact %c lo=1 hi=1 cert=7\n$2 = trapif %c, $s code=1\n%r: i64 = const 1\n", ""},
        {"facts of both sides", "fact %x lo=-4 hi=2 cert=7\nfact %y lo=3 hi=9 cert=8\n%g: i1 = icmp.sge %x, %y\n$2 = trapif %g, $s code=1\n%r: i64 = const 1\n", "F"},
        {"a fact after the check", "$2 = trapif %c, $s code=1\nfact %x lo=2 hi=9 cert=7\n%r: i64 = const 1\n", ""},
        {"a fact of one arm", "$1 = if %e {\nfact %x lo=2 hi=9 cert=7\n$3 = trapif %c, $s code=1\nyield $3\n} else {\nyield $s\n}\n$2 = trapif %c, $1 code=2\n%r: i64 = const 1\n", "F"},
        {"a fact before a loop", "fact %x lo=2 hi=9 cert=7\n%r: i64, $2 = loop (%i: i64 = %zero, $l = $s) {\n%d: i1 = icmp.uge %i, %three\nif %d {\nexit 1, %i, $l\n} else {\nyield\n}\n$3 = trapif %c, $l code=2\n%j: i64 = add %i, %one\nnext %j, $3\n}\n", "F"},
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[2048];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"one\" exit=1\ntrap 2 \"two\" exit=2\n"
                 "func @f(%%x: i64, %%y: i64, $s) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%three: i64 = const 3\n"
                 "%%no: i1 = const 0\n%%yes: i1 = const 1\n%%c: i1 = icmp.eq %%x, %%one\n%%e: i1 = icmp.eq %%y, %%one\n"
                 "%sreturn %%r, $2\n}\n", t[k].body);
        g_mod orig, m;
        bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: checks: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"checks", true, g_pass_checks, false}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        char why[8] = "";
        for (uint32_t i = 0; i < m.drops.len && i < 7; i++) why[i] = "CPEFOD"[((const g_dropinfo *)g_vec_at(&m.drops, i))->why];
        if (strcmp(why, t[k].why) != 0) fprintf(stderr, "pass_test: checks: %s: left out '%s', want '%s'\n", t[k].what, why, t[k].why);
        CHECK(strcmp(why, t[k].why) == 0);
        CHECK(count_op(&orig, G_TRAPIF) == count_op(&m, G_TRAPIF) + m.drops.len);
        for (uint64_t x = 0; x < 3; x++)
            for (uint64_t y = 0; y < 4; y++) {
                uint64_t was = ending(&orig, "f", x, y);
                if (was != ~0ull) CHECK(was == ending(&m, "f", x, y)); /* else a fact is false: nothing to keep */
                else CHECK(strstr(t[k].body, "fact") != nullptr);
            }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* What is asked of one value at once. `asks`: comparisons left; `looks`: tables of bits; `ifs`: ifs left. */
static void test_sets(void) {
    static const struct { const char *what, *body; uint32_t asks, looks, ifs; } t[] = {
#define EQ(r, k) "%" r "k: i64 = const " k "\n%" r ": i1 = icmp.eq %x, %" r "k\n"
        {"four equal, in ors", EQ("a", "32") EQ("b", "10") EQ("c", "13") EQ("d", "9") "%e: i1 = or %a, %b\n%g: i1 = or %c, %d\n%h: i1 = or %e, %g\n%r: i64 = zext %h\n", 1, 1, 1},
        {"two far apart stay", EQ("a", "32") EQ("b", "10") "%h: i1 = or %a, %b\n%r: i64 = zext %h\n", 2, 0, 0},
        {"two side by side", EQ("a", "11") EQ("b", "10") "%h: i1 = or %a, %b\n%r: i64 = zext %h\n", 1, 0, 0},
        {"three in 64", EQ("a", "100") EQ("b", "163") EQ("c", "130") "%e: i1 = or %a, %b\n%h: i1 = or %e, %c\n%r: i64 = zext %h\n", 1, 1, 1},
        {"three in 65 stay", EQ("a", "100") EQ("b", "164") EQ("c", "130") "%e: i1 = or %a, %b\n%h: i1 = or %e, %c\n%r: i64 = zext %h\n", 3, 0, 0},
        {"the last 64 numbers", EQ("a", "-1") EQ("b", "-64") EQ("c", "-3") "%e: i1 = or %a, %b\n%h: i1 = or %e, %c\n%r: i64 = zext %h\n", 1, 1, 1},
        {"between", "%l: i64 = const 48\n%u: i64 = const 57\n%a: i1 = icmp.uge %x, %l\n%b: i1 = icmp.ule %x, %u\n%h: i1 = and %a, %b\n%r: i64 = zext %h\n", 1, 0, 0},
        {"not between", "%l: i64 = const 48\n%u: i64 = const 57\n%a: i1 = icmp.ult %x, %l\n%b: i1 = icmp.ugt %x, %u\n%h: i1 = or %a, %b\n%r: i64 = zext %h\n", 1, 0, 0},
        {"past both", "%l: i64 = const 48\n%u: i64 = const 57\n%a: i1 = icmp.ugt %x, %l\n%b: i1 = icmp.ugt %x, %u\n%h: i1 = and %a, %b\n%r: i64 = zext %h\n", 1, 0, 0},
        {"signed stays", "%l: i64 = const 48\n%u: i64 = const 57\n%a: i1 = icmp.sge %x, %l\n%b: i1 = icmp.sle %x, %u\n%h: i1 = and %a, %b\n%r: i64 = zext %h\n", 2, 0, 0},
        {"of two values stays", "%l: i64 = const 48\n%u: i64 = const 57\n%a: i1 = icmp.uge %x, %l\n%b: i1 = icmp.ule %y, %u\n%h: i1 = and %a, %b\n%r: i64 = zext %h\n", 2, 0, 0},
        {"between, by ifs", "%l: i64 = const 48\n%u: i64 = const 57\n%a: i1 = icmp.uge %x, %l\n%r: i64 = if %a {\n%b: i1 = icmp.ule %x, %u\n%z: i64 = zext %b\nyield %z\n} else {\n%o: i64 = const 0\nyield %o\n}\n", 1, 0, 0},
        {"four, by a block", "%o: i64 = const 1\n%n: i64 = const 0\n%r: i64 = block {\n" EQ("a", "32") "if %a {\nexit 1, %o\n} else {\nyield\n}\n" EQ("b", "10") "if %b {\nexit 1, %o\n} else {\nyield\n}\n" EQ("c", "13") "if %c {\nexit 1, %o\n} else {\nyield\n}\n" EQ("d", "9") "if %d {\nexit 1, %o\n} else {\nyield\n}\nyield %n\n}\n", 1, 1, 1},
        {"an answer about another value given in a block", "%o: i64 = const 1\n%n: i64 = const 0\n%t: i64 = const 2\n%a: i1 = icmp.eq %x, %t\n%r: i64 = block {\n%b: i1 = icmp.eq %y, %n\nif %b {\n%z: i64 = zext %a\nexit 1, %z\n} else {\nyield\n}\nyield %o\n}\n", 2, 0, 1},
        {"other numbers than 0 and 1 stay", "%l: i64 = const 48\n%u: i64 = const 57\n%a: i1 = icmp.uge %x, %l\n%r: i64 = if %a {\n%b: i1 = icmp.ule %x, %u\n%z: i64 = zext %b\nyield %z\n} else {\n%o: i64 = const 2\nyield %o\n}\n", 2, 0, 1},
        {"a question about the answer", EQ("a", "11") EQ("b", "10") "%h: i1 = or %a, %b\n%z: i64 = zext %h\n%o: i64 = const 0\n%i: i1 = icmp.eq %z, %o\n" EQ("c", "12") "%d: i64 = const 1\n%j: i1 = icmp.ult %z, %d\n%g: i1 = and %i, %j\n%r: i64 = zext %g\n", 1, 0, 0},
        {"two blocks, the state through both", "%o: i64 = const 1\n%n: i64 = const 0\n%w: i64, $1 = block {\n" EQ("a", "32") "if %a {\nexit 1, %o, $s\n} else {\nyield\n}\n" EQ("b", "10") "%e: i64 = zext %b\nyield %e, $s\n}\n%r: i64, $2 = block {\n%h: i1 = icmp.ne %w, %n\nif %h {\nexit 1, %o, $1\n} else {\nyield\n}\n" EQ("c", "13") "%f: i64 = zext %c\nyield %f, $1\n}\nreturn %r, $2\n}\nfunc @g(%x: i64, %y: i64, $s) -> (i64, st) {\n%r: i64 = const 0\n", 1, 1, 1},
        {"an if that does nothing", "if %q {\nyield\n} else {\nyield\n}\n%r: i64 = zext %q\n", 1, 0, 0},
        {"an if that leaves stays", "if %q {\nreturn %x, $s\n} else {\nyield\n}\n%r: i64 = zext %q\n", 1, 0, 1},
#undef EQ
    };
    static const uint64_t v[] = {0, 8, 9, 10, 11, 12, 13, 14, 31, 32, 33, 47, 48, 49, 57, 58, 99, 100, 101, 129, 130, 131, 162, 163, 164, 165,
                                 0x8000000000000000, 0xffffffffffffffbf, 0xffffffffffffffc0, 0xffffffffffffffc1, 0xfffffffffffffffc, 0xfffffffffffffffd, 0xfffffffffffffffe, UINT64_MAX};
    const g_pass list[] = {{"merge", false, g_pass_merge, false}, {"sets", false, g_pass_sets, false}, {"aegraph", false, g_pass_aegraph, false}};
    const g_pass_opts opts = {.opt_level = 1, .verify_each = true};
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[2048];
        snprintf(text, sizeof text, "gir 1 ptrbits=64\nfunc @f(%%x: i64, %%y: i64, $s) -> (i64, st) {\n%%q: i1 = icmp.ult %%x, %%y\n%sreturn %%r, $s\n}\n", t[k].body);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: sets: %s\n", t[k].what); continue; }
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 3, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        const uint32_t asks = count_op(&m, G_ICMP), looks = count_op(&m, G_SHR_U), ifs = count_op(&m, G_IF);
        if (asks != t[k].asks || looks != t[k].looks || ifs != t[k].ifs)
            fprintf(stderr, "pass_test: sets: %s: %u %u %u, want %u %u %u\n", t[k].what, asks, looks, ifs, t[k].asks, t[k].looks, t[k].ifs);
        CHECK(asks == t[k].asks && looks == t[k].looks && ifs == t[k].ifs);
        for (size_t i = 0; i < sizeof v / sizeof v[0]; i++)
            for (uint64_t y = 5; y < 100; y += 50) CHECK(ending(&orig, "f", v[i], y) == ending(&m, "f", v[i], y));
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

typedef struct { char *at; size_t left; uint32_t names, rnd; bool two; } asking;

static uint32_t draw(asking *g, uint32_t n) {
    g->rnd ^= g->rnd << 13, g->rnd ^= g->rnd >> 17, g->rnd ^= g->rnd << 5;
    return g->rnd % n;
}

[[gnu::format(printf, 2, 3)]] static void say(asking *g, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    const int n = vsnprintf(g->at, g->left, f, ap);
    va_end(ap);
    if (n > 0 && (size_t)n < g->left) g->at += n, g->left -= (size_t)n;
}

/* Writes something that makes an i1 from comparisons of the i8 %b, and of %c when g->two, `deep` regions and joints at most; its name. */
static uint32_t question_of(asking *g, uint32_t deep) {
    static const char *const p[] = {"eq", "ne", "ult", "ule", "ugt", "uge", "eq", "eq"};
    static const uint32_t near[] = {0, 1, 9, 10, 13, 32, 48, 57, 63, 64, 65, 90, 97, 122, 127, 128, 191, 192, 254, 255};
    const uint32_t kind = deep ? draw(g, 5) : 0;
    if (kind == 0) {
        const uint32_t k = g->names++, r = g->names++;
        say(g, "%%v%u: i8 = const %u\n%%v%u: i1 = icmp.%s %%%c, %%v%u\n", k, near[draw(g, 20)], r, p[draw(g, 8)], g->two && draw(g, 2) ? 'c' : 'b', k);
        return r;
    }
    const uint32_t a = question_of(g, deep - 1);
    if (kind == 1 || kind == 2) {
        const uint32_t b = question_of(g, deep - 1), r = g->names++;
        say(g, "%%v%u: i1 = %s %%v%u, %%v%u\n", r, kind == 1 ? "or" : "and", a, b);
        return r;
    }
    const uint32_t r = g->names++;
    if (kind == 3) { /* one arm or both ask on */
        say(g, "%%v%u: i1 = if %%v%u {\n", r, a);
        uint32_t b = question_of(g, deep - 1);
        say(g, "yield %%v%u\n} else {\n", b);
        if (draw(g, 2)) say(g, "%%v%u: i1 = const %u\n", b = g->names++, draw(g, 2));
        else b = question_of(g, deep - 1);
        say(g, "yield %%v%u\n}\n", b);
        return r;
    }
    const uint32_t k = g->names++;
    say(g, "%%v%u: i1 = block {\n%%v%u: i1 = const %u\nif %%v%u {\nexit 1, %%v%u\n} else {\nyield\n}\n", r, k, draw(g, 2), a, k);
    const uint32_t b = question_of(g, deep - 1);
    say(g, "yield %%v%u\n}\n", b);
    return r;
}

/* Questions of every shape about a byte, each asked of all 256 before and after; then about two bytes at once. */
static void test_sets_all(void) {
    static char text[1 << 16];
    const g_pass list[] = {{"sets", false, g_pass_sets, false}, {"aegraph", false, g_pass_aegraph, false}};
    const g_pass_opts opts = {.opt_level = 1, .verify_each = true};
    uint32_t fewer = 0;
    for (uint32_t seed = 1; seed <= 1000; seed++) {
        asking g = {text, sizeof text, 0, seed * 2654435761u, seed > 400};
        say(&g, "gir 1 ptrbits=64\nfunc @f(%%x: i64, %%y: i64, $s) -> (i64, st) {\n%%b: i8 = trunc %%x\n%%c: i8 = trunc %%y\n");
        const uint32_t q = question_of(&g, 1 + seed % 4);
        say(&g, "%%r: i64 = zext %%v%u\nreturn %%r, $s\n}\n", q);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) return;
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 2, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        fewer += count_op(&m, G_ICMP) < count_op(&orig, G_ICMP);
        bool same = true;
        static const uint8_t other[] = {0, 1, 9, 10, 13, 32, 33, 57, 64, 97, 127, 128, 254, 255};
        for (uint64_t x = 0; x < 256 && same; x += g.two ? 3 : 1)
            for (size_t i = 0; i < (g.two ? sizeof other : 1) && same; i++) same = ending(&orig, "f", g.two && x % 2 ? other[x % sizeof other] : x, other[i]) == ending(&m, "f", g.two && x % 2 ? other[x % sizeof other] : x, other[i]);
        if (!same) fprintf(stderr, "pass_test: sets: another answer:\n%s", text);
        CHECK(same);
        g_mod_free(&orig);
        g_mod_free(&m);
    }
    CHECK(fewer > 150);
}

/* The "order" pass alone. `stay`: for each check in the text, + when it has to stay and - when it goes; answers are
 * compared on every pair of a few values and those next to the ends. */
static void test_order(void) {
    static const struct { const char *what, *body, *stay; } t[] = {
        {"v < n <= len", "%a: i1 = icmp.ugt %y, %z\n$1 = trapif %a, $s code=1\n%b: i1 = icmp.uge %x, %y\n$2 = trapif %b, $1 code=2\n%c: i1 = icmp.uge %x, %z\n$3 = trapif %c, $2 code=3\n", "++-"},
        {"v <= n <= len does not make v < len", "%a: i1 = icmp.ugt %y, %z\n$1 = trapif %a, $s code=1\n%b: i1 = icmp.ugt %x, %y\n$2 = trapif %b, $1 code=2\n%c: i1 = icmp.uge %x, %z\n$3 = trapif %c, $2 code=3\n", "+++"},
        {"the other way round", "%a: i1 = icmp.ugt %y, %z\n$1 = trapif %a, $s code=1\n%b: i1 = icmp.uge %x, %y\n$2 = trapif %b, $1 code=2\n%c: i1 = icmp.uge %z, %x\n$3 = trapif %c, $2 code=3\n", "+++"},
        {"the then arm", "$3 = if %lt {\n%c: i1 = icmp.uge %x, %y\n$4 = trapif %c, $s code=1\nyield $4\n} else {\nyield $s\n}\n", "-"},
        {"the else arm", "$3 = if %lt {\nyield $s\n} else {\n%c: i1 = icmp.uge %x, %y\n$4 = trapif %c, $s code=1\nyield $4\n}\n", "+"},
        {"behind an if whose else arm does not come back", "$2 = if %lt {\nyield $s\n} else {\nreturn %x, $s\n}\n%c: i1 = icmp.uge %x, %y\n$3 = trapif %c, $2 code=1\n", "-"},
        {"behind an if whose then arm does not come back", "$2 = if %lt {\nreturn %x, $s\n} else {\nyield $s\n}\n%c: i1 = icmp.ult %x, %y\n$3 = trapif %c, $2 code=1\n", "-"},
        {"behind an if both of whose arms come back", "$2 = if %lt {\nyield $s\n} else {\nyield $s\n}\n%c: i1 = icmp.uge %x, %y\n$3 = trapif %c, $2 code=1\n", "+"},
        {"what was learned in an arm is forgotten", "$2 = if %e {\n%b: i1 = icmp.uge %x, %y\n$4 = trapif %b, $s code=1\nyield $4\n} else {\nyield $s\n}\n%c: i1 = icmp.uge %x, %y\n$3 = trapif %c, $2 code=2\n", "++"},
        {"x + 1 below what x is below by one more", "%b: i1 = icmp.uge %x, %y\n$1 = trapif %b, $s code=1\n%i: i64 = add %x, %one\n%c: i1 = icmp.ugt %i, %y\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"x + 1 is not below what x is below", "%b: i1 = icmp.uge %x, %y\n$1 = trapif %b, $s code=1\n%i: i64 = add %x, %one\n%c: i1 = icmp.uge %i, %y\n$3 = trapif %c, $1 code=2\n", "++"},
        {"x + 1 may go round to 0", "%i: i64 = add %x, %one\n%c: i1 = icmp.ult %i, %x\n$3 = trapif %c, $s code=1\n", "+"},
        {"x + 1 made before x was bounded", "%i: i64 = add %x, %one\n%b: i1 = icmp.uge %x, %y\n$1 = trapif %b, $s code=1\n%c: i1 = icmp.ule %i, %x\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"x - 1 may go round", "%i: i64 = sub %x, %one\n%c: i1 = icmp.ugt %i, %x\n$3 = trapif %c, $s code=1\n", "+"},
        {"x - 1 where x is not 0", "%b: i1 = icmp.eq %x, %zero\n$1 = trapif %b, $s code=1\n%i: i64 = sub %x, %one\n%c: i1 = icmp.uge %i, %x\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"x + -1 where x is not 0", "%m: i64 = const -1\n%b: i1 = icmp.eq %x, %zero\n$1 = trapif %b, $s code=1\n%i: i64 = add %x, %m\n%c: i1 = icmp.uge %i, %x\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"x - y where y is not above x", "%b: i1 = icmp.ugt %y, %x\n$1 = trapif %b, $s code=1\n%i: i64 = sub %x, %y\n%c: i1 = icmp.ugt %i, %x\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"x - y may go round", "%i: i64 = sub %x, %y\n%c: i1 = icmp.ugt %i, %x\n$3 = trapif %c, $s code=1\n", "+"},
        {"a sum that was asked and did not go round", "%i: i64, %o: i1 = addo.u %x, %y\n$1 = trapif %o, $s code=1\n%c: i1 = icmp.ult %i, %x\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"a sum that was asked: its bit itself", "%i: i64, %o: i1 = addo.u %x, %y\n%c: i1 = icmp.ult %i, %x\n$3 = trapif %c, $s code=1\n", "+"},
        {"a difference that was asked", "%i: i64, %o: i1 = subo.u %x, %y\n$1 = trapif %o, $s code=1\n%c: i1 = icmp.ugt %i, %x\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"x + y may go round", "%i: i64 = add %x, %y\n%c: i1 = icmp.ult %i, %x\n$3 = trapif %c, $s code=1\n", "+"},
        {"the arm where x is at most y", "%b: i1 = icmp.ule %x, %y\n$3 = if %b {\n%c: i1 = icmp.ugt %x, %y\n$1 = trapif %c, $s code=1\n%d: i1 = icmp.uge %x, %y\n$2 = trapif %d, $1 code=2\nyield $2\n} else {\nyield $s\n}\n", "-+"},
        {"the product of two bits is not its overflow", "%i: i1, %o: i1 = mulo.u %lt, %e\n$3 = trapif %i, $s code=1\n", "+"},
        {"the sum of two bits is not its overflow", "fact %lt lo=0 hi=0 cert=1\n%i: i1, %o: i1 = addo.u %lt, %e\n$3 = trapif %i, $s code=1\n", "+"},
        {"a sum of two bits that is 0 may have gone round", "%i: i1, %o: i1 = addo.u %lt, %e\n$1 = trapif %i, $s code=1\n%c: i1 = icmp.ult %i, %e\n$3 = trapif %c, $1 code=2\n", "++"},
        {"a signed sum says nothing", "%i: i64, %o: i1 = addo.s %x, %y\n$1 = trapif %o, $s code=1\n%c: i1 = icmp.ult %i, %x\n$3 = trapif %c, $1 code=2\n", "++"},
        {"subo of what is not above", "%b: i1 = icmp.ugt %y, %x\n$1 = trapif %b, $s code=1\n%i: i64, %o: i1 = subo.u %x, %y\n$3 = trapif %o, $1 code=2\n", "+-"},
        {"addo of an x that is below something", "%b: i1 = icmp.uge %x, %y\n$1 = trapif %b, $s code=1\n%i: i64, %o: i1 = addo.u %x, %one\n$3 = trapif %o, $1 code=2\n", "+-"},
        {"addo of 2 to an x that is below something", "%b: i1 = icmp.uge %x, %y\n$1 = trapif %b, $s code=1\n%i: i64, %o: i1 = addo.u %x, %two\n$3 = trapif %o, $1 code=2\n", "++"},
        {"addo of two with facts", "fact %x lo=0 hi=0x7fffffffffffffff cert=1\nfact %y lo=0 hi=0x8000000000000000 cert=2\n%i: i64, %o: i1 = addo.u %x, %y\n$3 = trapif %o, $s code=1\n", "-"},
        {"addo of two with facts, one too far", "fact %x lo=0 hi=0x8000000000000000 cert=1\nfact %y lo=0 hi=0x8000000000000000 cert=2\n%i: i64, %o: i1 = addo.u %x, %y\n$3 = trapif %o, $s code=1\n", "+"},
        {"mulo of two with facts", "fact %x lo=0 hi=0xffffffff cert=1\nfact %y lo=0 hi=0x100000001 cert=2\n%i: i64, %o: i1 = mulo.u %x, %y\n$3 = trapif %o, $s code=1\n", "-"},
        {"mulo of two with facts, one too far", "fact %x lo=0 hi=0x100000000 cert=1\nfact %y lo=0 hi=0x100000000 cert=2\n%i: i64, %o: i1 = mulo.u %x, %y\n$3 = trapif %o, $s code=1\n", "+"},
        {"the product of a mulo is not its bit", "fact %x lo=0 hi=3 cert=1\nfact %y lo=0 hi=3 cert=2\n%i: i64, %o: i1 = mulo.u %x, %y\n%c: i1 = icmp.eq %i, %zero\n$3 = trapif %c, $s code=1\n", "+"},
        {"a fact past the end says nothing", "fact %x lo=-1 hi=5 cert=1\n%c: i1 = icmp.ugt %x, %five\n$3 = trapif %c, $s code=1\n", "+"},
        {"a fact in one arm", "$2 = if %e {\nfact %x lo=0 hi=3 cert=1\nyield $s\n} else {\nyield $s\n}\n%c: i1 = icmp.ugt %x, %five\n$3 = trapif %c, $2 code=1\n", "+"},
        {"a lower bound", "fact %x lo=6 hi=-1 cert=1\n%c: i1 = icmp.ule %x, %five\n$3 = trapif %c, $s code=1\n", "-"},
        {"a lower bound that is not enough", "fact %x lo=5 hi=-1 cert=1\n%c: i1 = icmp.ule %x, %five\n$3 = trapif %c, $s code=1\n", "+"},
        {"what a remainder is below", "%y1: i64 = or %y, %one\n%q: i64, $1 = rem.u %x, %y1, $s\n%c: i1 = icmp.uge %q, %y1\n$3 = trapif %c, $1 code=1\n", "-"},
        {"a remainder is not below less", "%y1: i64 = or %y, %one\n%q: i64, $1 = rem.u %x, %y1, $s\n%i: i64 = add %q, %one\n%c: i1 = icmp.uge %i, %y1\n$3 = trapif %c, $1 code=1\n", "+"},
        {"a signed remainder", "%y1: i64 = or %y, %one\n%q: i64, $1 = rem.s %x, %y1, $s\n%c: i1 = icmp.uge %q, %y1\n$3 = trapif %c, $1 code=1\n", "+"},
        {"a quotient", "%y1: i64 = or %y, %one\n%q: i64, $1 = div.u %x, %y1, $s\n%c: i1 = icmp.ugt %q, %x\n$3 = trapif %c, $1 code=1\n", "-"},
        {"and", "%q: i64 = and %x, %y\n%c: i1 = icmp.ugt %q, %x\n$1 = trapif %c, $s code=1\n%d: i1 = icmp.ugt %q, %y\n$3 = trapif %d, $1 code=2\n", "--"},
        {"or", "%q: i64 = or %x, %y\n%c: i1 = icmp.ult %q, %x\n$1 = trapif %c, $s code=1\n%d: i1 = icmp.ult %q, %y\n$3 = trapif %d, $1 code=2\n", "--"},
        {"a shift down", "%k: i64 = const 60\n%q: i64 = shr.u %x, %k\n%f: i64 = const 15\n%c: i1 = icmp.ugt %q, %f\n$3 = trapif %c, $s code=1\n", "-"},
        {"a shift down by one less", "%k: i64 = const 59\n%q: i64 = shr.u %x, %k\n%f: i64 = const 15\n%c: i1 = icmp.ugt %q, %f\n$3 = trapif %c, $s code=1\n", "+"},
        {"a signed shift down", "%k: i64 = const 60\n%q: i64 = shr.s %x, %k\n%f: i64 = const 15\n%c: i1 = icmp.ugt %q, %f\n$3 = trapif %c, $s code=1\n", "+"},
        {"a zext keeps the number", "%n: i8 = trunc %x\n%w: i64 = zext %n\n%f: i64 = const 255\n%c: i1 = icmp.ugt %w, %f\n$3 = trapif %c, $s code=1\n", "-"},
        {"a sext does not", "%n: i8 = trunc %x\n%w: i64 = sext %n\n%f: i64 = const 255\n%c: i1 = icmp.ugt %w, %f\n$3 = trapif %c, $s code=1\n", "+"},
        {"a trunc of what fits", "fact %x lo=0 hi=255 cert=1\n%n: i8 = trunc %x\n%w: i64 = zext %n\n%c: i1 = icmp.ne %w, %x\n$3 = trapif %c, $s code=1\n", "-"},
        {"a trunc of what does not", "fact %x lo=0 hi=256 cert=1\n%n: i8 = trunc %x\n%w: i64 = zext %n\n%c: i1 = icmp.ne %w, %x\n$3 = trapif %c, $s code=1\n", "+"},
        {"signed, both known not to be negative", "fact %x lo=0 hi=9 cert=1\nfact %y lo=0 hi=0x7fffffffffffffff cert=2\n%b: i1 = icmp.sge %x, %y\n$1 = trapif %b, $s code=1\n%c: i1 = icmp.uge %x, %y\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"signed, one may be negative", "fact %x lo=0 hi=9 cert=1\nfact %y lo=0 hi=0x8000000000000000 cert=2\n%b: i1 = icmp.slt %y, %x\n$1 = trapif %b, $s code=1\n%c: i1 = icmp.ult %y, %x\n$3 = trapif %c, $1 code=2\n", "++"},
        {"a signed check that says nothing of the unsigned", "%b: i1 = icmp.sge %x, %y\n$1 = trapif %b, $s code=1\n%c: i1 = icmp.uge %x, %y\n$3 = trapif %c, $1 code=2\n", "++"},
        {"not equal, and at most: below", "%b: i1 = icmp.ugt %x, %y\n$1 = trapif %b, $s code=1\n%d: i1 = icmp.eq %x, %y\n$2 = trapif %d, $1 code=2\n%c: i1 = icmp.uge %x, %y\n$3 = trapif %c, $2 code=3\n", "++-"},
        {"equal", "%b: i1 = icmp.ne %x, %y\n$1 = trapif %b, $s code=1\n%c: i1 = icmp.ne %y, %x\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"neither of an or", "%b: i1 = icmp.uge %x, %y\n%d: i1 = icmp.uge %y, %z\n%o: i1 = or %b, %d\n$1 = trapif %o, $s code=1\n%c: i1 = icmp.uge %x, %z\n$3 = trapif %c, $1 code=2\n", "+-"},
        {"not both of an and", "%b: i1 = icmp.uge %x, %y\n%d: i1 = icmp.uge %y, %z\n%o: i1 = and %b, %d\n$1 = trapif %o, $s code=1\n%c: i1 = icmp.uge %x, %z\n$3 = trapif %c, $1 code=2\n", "++"},
        {"an or with one side open", "%b: i1 = icmp.uge %x, %y\n$1 = trapif %b, $s code=1\n%o: i1 = or %b, %e\n$3 = trapif %o, $1 code=2\n", "++"},
        {"an and with one side false", "%b: i1 = icmp.uge %x, %y\n$1 = trapif %b, $s code=1\n%o: i1 = and %e, %b\n$3 = trapif %o, $1 code=2\n", "+-"},
        {"a counter below its end", "$3 = loop (%i: i64 = %zero, $l = $s) {\n$m = block {\n%h: i1 = icmp.ult %i, %y\nif %h {\n%c: i1 = icmp.uge %i, %y\n$k = trapif %c, $l code=1\nexit 1, $k\n} else {\nyield\n}\nexit 1, $l\n}\n%j: i64 = add %i, %one\nnext %j, $m\n}\n", "-"},
        {"a counter against another end", "$3 = loop (%i: i64 = %zero, $l = $s) {\n$m = block {\n%h: i1 = icmp.ult %i, %y\nif %h {\n%c: i1 = icmp.uge %i, %z\n$k = trapif %c, $l code=1\nexit 1, $k\n} else {\nyield\n}\nexit 1, $l\n}\n%j: i64 = add %i, %one\nnext %j, $m\n}\n", "+"},
        {"a stack that grows only below its end", "$3 = loop (%i: i64 = %zero, %p: i64 = %zero, $l = $s) {\n%h: i1 = icmp.uge %i, %five\nif %h {\nexit 1, $l\n} else {\nyield\n}\n%q: i64, $m = block {\n%b: i1 = icmp.eq %i, %two\nif %b {\n%w: i1 = icmp.ult %p, %y\nif %w {\n%u: i64 = add %p, %one\nexit 2, %u, $l\n} else {\nyield\n}\nyield\n} else {\nyield\n}\n%t: i1 = icmp.eq %p, %zero\nif %t {\nexit 1, %p, $l\n} else {\nyield\n}\n%o: i64 = sub %p, %one\n%c: i1 = icmp.uge %o, %y\n$k = trapif %c, $l code=1\nyield %o, $k\n}\n%j: i64 = add %i, %one\nnext %j, %q, $m\n}\n", "-"},
        {"a stack that grows by two", "$3 = loop (%i: i64 = %zero, %p: i64 = %zero, $l = $s) {\n%h: i1 = icmp.uge %i, %five\nif %h {\nexit 1, $l\n} else {\nyield\n}\n%q: i64, $m = block {\n%b: i1 = icmp.eq %i, %two\nif %b {\n%w: i1 = icmp.ult %p, %y\nif %w {\n%u: i64 = add %p, %two\nexit 2, %u, $l\n} else {\nyield\n}\nyield\n} else {\nyield\n}\n%t: i1 = icmp.eq %p, %zero\nif %t {\nexit 1, %p, $l\n} else {\nyield\n}\n%o: i64 = sub %p, %one\n%c: i1 = icmp.uge %o, %y\n$k = trapif %c, $l code=1\nyield %o, $k\n}\n%j: i64 = add %i, %one\nnext %j, %q, $m\n}\n", "+"},
        {"a stack that begins anywhere", "$3 = loop (%i: i64 = %zero, %p: i64 = %x, $l = $s) {\n%h: i1 = icmp.uge %i, %five\nif %h {\nexit 1, $l\n} else {\nyield\n}\n%q: i64, $m = block {\n%b: i1 = icmp.eq %i, %two\nif %b {\n%w: i1 = icmp.ult %p, %y\nif %w {\n%u: i64 = add %p, %one\nexit 2, %u, $l\n} else {\nyield\n}\nyield\n} else {\nyield\n}\n%t: i1 = icmp.eq %p, %zero\nif %t {\nexit 1, %p, $l\n} else {\nyield\n}\n%o: i64 = sub %p, %one\n%c: i1 = icmp.uge %o, %y\n$k = trapif %c, $l code=1\nyield %o, $k\n}\n%j: i64 = add %i, %one\nnext %j, %q, $m\n}\n", "+"},
    };
    static const uint64_t v[] = {0, 1, 2, 3, 5, 6, 0x7fffffffffffffff, 0x8000000000000000, 0xfffffffffffffffe, UINT64_MAX};
    enum { NV = sizeof v / sizeof v[0] };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[2048];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"one\" exit=1\ntrap 2 \"two\" exit=2\ntrap 3 \"three\" exit=3\n"
                 "func @f(%%x: i64, %%y: i64, $s) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%two: i64 = const 2\n%%five: i64 = const 5\n"
                 "%%z: i64 = xor %%y, %%two\n%%e: i1 = icmp.eq %%y, %%one\n%%lt: i1 = icmp.ult %%x, %%y\n"
                 "%sreturn %%x, $3\n}\n", t[k].body);
        g_mod orig, m;
        bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: order: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"order", true, g_pass_order, false}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        char stay[8] = "";
        uint32_t left = 0, len = 0;
        for (uint32_t n = 0, j = 0; n < orig.nodes.len && len < 7; n++) {
            const g_nodeinfo *was = g_mod_node(&orig, (g_node){n});
            if (was->op != G_TRAPIF) continue;
            while (j < m.nodes.len && g_mod_node(&m, (g_node){j})->op != G_TRAPIF) j++;
            const bool same = j < m.nodes.len && g_mod_node(&m, (g_node){j})->aux == was->aux;
            stay[len++] = same ? '+' : '-';
            left += same;
            j += same;
        }
        if (strcmp(stay, t[k].stay) != 0) fprintf(stderr, "pass_test: order: %s: '%s', want '%s'\n", t[k].what, stay, t[k].stay);
        CHECK(strcmp(stay, t[k].stay) == 0);
        CHECK(count_op(&m, G_TRAPIF) == left && m.drops.len == len - left);
        for (uint32_t i = 0; i < m.drops.len; i++) CHECK(((const g_dropinfo *)g_vec_at(&m.drops, i))->why == G_DROP_ORDER);
        for (size_t i = 0; i < (size_t)NV * NV; i++) {
            const uint64_t was = ending(&orig, "f", v[i / NV], v[i % NV]);
            if (was != ~0ull) CHECK(was == ending(&m, "f", v[i / NV], v[i % NV]));
        }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* Remainders the order of values decides ("order" alone), and checks of several things ("apart" alone).
 * `left`: the remainders, or checks, after it; `made`: the selects; `gone`: the checks "order" leaves out. */
static void test_ring_apart(void) {
#define RING(add) "%n: i1 = icmp.eq %y, %zero\n$1 = trapif %n, $s code=1\n%b: i64 = rem.u.nt %x, %y\n$2 = loop (%i: i64 = %b, %k: i64 = %zero, $l = $1) {\n" \
    "%h: i1 = icmp.uge %k, %five\nif %h {\n$e = store %out, %i, $l align=8\nexit 1, $e\n} else {\nyield\n}\n%j: i64 = add %i, " add "\n%m: i64 = rem.u.nt %j, %y\n%o: i64 = add %k, %one\nnext %m, %o, $l\n}\n%r: i64, $9 = load %out, $2 align=8\n"
    static const struct { const char *what, *body; bool rem; uint32_t left, made, gone; } t[] = {
        {"x below y", "%c: i1 = icmp.uge %x, %y\n$1 = trapif %c, $s code=1\n%r: i64, $2 = rem.u %x, %y, $1\n$9 = trapif %e, $2 code=2\n", true, 0, 0, 0},
        {"x at most y, by the one that asks for 0", "%n: i1 = icmp.eq %y, %zero\n$1 = trapif %n, $s code=1\n%c: i1 = icmp.ugt %x, %y\n$2 = trapif %c, $1 code=2\n%r: i64, $9 = rem.u %x, %y, $2\n", true, 0, 1, 0},
        {"x at most y, which may be 0", "%c: i1 = icmp.ugt %x, %y\n$1 = trapif %c, $s code=1\n%r: i64, $9 = rem.u %x, %y, $1\n", true, 1, 0, 0},
        {"x at most y", "%n: i1 = icmp.eq %y, %zero\n$1 = trapif %n, $s code=1\n%c: i1 = icmp.ugt %x, %y\n$9 = trapif %c, $1 code=2\n%r: i64 = rem.u.nt %x, %y\n", true, 0, 1, 0},
        {"x at most y + 1", "%n: i1 = icmp.uge %y, %big\n$1 = trapif %n, $s code=1\n%q: i64 = add %y, %one\n%c: i1 = icmp.ugt %x, %q\n%f: i1 = icmp.eq %y, %zero\n%d: i1 = or %c, %f\n$9 = trapif %d, $1 code=2\n%r: i64 = rem.u.nt %x, %y\n", true, 1, 0, 0},
        {"a place in a ring", RING("%one"), true, 1, 1, 0},
        {"a place in a ring, two on", RING("%two"), true, 2, 0, 0},
        {"what the select gives is below y", "%n: i1 = icmp.eq %y, %zero\n$1 = trapif %n, $s code=1\n%c: i1 = icmp.ugt %x, %y\n$2 = trapif %c, $1 code=2\n%q: i1 = icmp.eq %x, %y\n%r: i64 = select %q, %zero, %x\n%w: i1 = icmp.uge %r, %y\n$9 = trapif %w, $2 code=3\n", true, 0, 1, 1},
        {"what the select gives is below y, asked as y == x", "%n: i1 = icmp.eq %y, %zero\n$1 = trapif %n, $s code=1\n%c: i1 = icmp.ugt %x, %y\n$2 = trapif %c, $1 code=2\n%q: i1 = icmp.eq %y, %x\n%r: i64 = select %q, %zero, %x\n%w: i1 = icmp.uge %r, %y\n$9 = trapif %w, $2 code=3\n", true, 0, 1, 1},
        {"the select asks for another value than it gives", "%n: i1 = icmp.eq %y, %zero\n$1 = trapif %n, $s code=1\n%c: i1 = icmp.ugt %x, %y\n$2 = trapif %c, $1 code=2\n%q: i1 = icmp.eq %y, %five\n%r: i64 = select %q, %zero, %x\n%w: i1 = icmp.uge %r, %y\n$9 = trapif %w, $2 code=3\n", true, 0, 1, 0},
        {"what it gives may be y, a 0", "%c: i1 = icmp.ugt %x, %y\n$2 = trapif %c, $s code=2\n%q: i1 = icmp.eq %x, %y\n%r: i64 = select %q, %zero, %x\n%w: i1 = icmp.uge %r, %y\n$9 = trapif %w, $2 code=3\n", true, 0, 1, 0},
        {"two things", "%c: i1 = icmp.ugt %x, %y\n%d: i1 = icmp.eq %x, %five\n%o: i1 = or %c, %d\n$9 = trapif %o, $s code=1\n%r: i64 = add %x, %one\n", false, 2, 0, 0},
        {"four things", "%c: i1 = icmp.ugt %x, %y\n%d: i1 = icmp.eq %x, %five\n%f: i1 = icmp.eq %y, %two\n%o: i1 = or %c, %d\n%p: i1 = or %e, %f\n%q: i1 = or %o, %p\n$9 = trapif %q, $s code=1\n%r: i64 = add %x, %one\n", false, 4, 0, 0},
        {"five things", "%c: i1 = icmp.ugt %x, %y\n%d: i1 = icmp.eq %x, %five\n%f: i1 = icmp.eq %y, %two\n%g: i1 = icmp.eq %y, %zero\n%o: i1 = or %c, %d\n%p: i1 = or %e, %f\n%q: i1 = or %o, %p\n%h: i1 = or %g, %q\n$9 = trapif %h, $s code=1\n%r: i64 = add %x, %one\n", false, 1, 0, 0},
        {"two things, and then five", "%c: i1 = icmp.ugt %x, %y\n%d: i1 = icmp.eq %x, %five\n%f: i1 = icmp.eq %y, %two\n%g: i1 = icmp.eq %y, %zero\n%o: i1 = or %c, %d\n$1 = trapif %o, $s code=2\n%p: i1 = or %e, %f\n%q: i1 = or %o, %p\n%h: i1 = or %g, %q\n$9 = trapif %h, $1 code=1\n%r: i64 = add %x, %one\n", false, 3, 0, 0},
        {"both of two", "%c: i1 = icmp.ugt %x, %y\n%d: i1 = icmp.eq %x, %five\n%o: i1 = and %c, %d\n$9 = trapif %o, $s code=1\n%r: i64 = add %x, %one\n", false, 1, 0, 0},
    };
#undef RING
    static const uint64_t v[] = {0, 1, 2, 3, 4, 5, 6, 7, 0x8000000000000000, 0xfffffffffffffffe, UINT64_MAX};
    enum { NV = sizeof v / sizeof v[0] };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[2048];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"one\" exit=1\ntrap 2 \"two\" exit=2\ntrap 3 \"three\" exit=3\n"
                 "func @f(%%x: i64, %%y: i64, $s0) -> (i64, st) {\n%%out: ptr, $s = slot $s0 size=8 align=8\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%two: i64 = const 2\n%%five: i64 = const 5\n"
                 "%%big: i64 = const 99\n%%e: i1 = icmp.eq %%y, %%one\n%sreturn %%r, $9\n}\n", t[k].body);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: ring: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"order", true, g_pass_order, G_PASS_EVERY}, {"apart", false, g_pass_apart, G_PASS_EVERY}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, &list[t[k].rem ? 0 : 1], 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        const uint32_t left = count_op(&m, t[k].rem ? G_REM_U : G_TRAPIF), made = count_op(&m, G_SELECT);
        if (left != t[k].left || made != t[k].made) fprintf(stderr, "pass_test: ring: %s: %u left, %u made\n", t[k].what, left, made);
        CHECK(left == t[k].left && made == t[k].made);
        CHECK(!t[k].rem || count_op(&orig, G_TRAPIF) - count_op(&m, G_TRAPIF) == t[k].gone);
        for (size_t i = 0; i < (size_t)NV * NV; i++) CHECK(ending(&orig, "f", v[i / NV], v[i % NV]) == ending(&m, "f", v[i / NV], v[i % NV]));
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* A sum made on the ways that ask for it is not put back: "late" comes once, behind the last round. */
static void test_after(void) {
    static const char text[] =
        "gir 1 ptrbits=64\nfunc @f(%x: i64, %y: i64, $s) -> (i64, st) {\n%z: i64 = const 0\n%o: i64 = const 1\n"
        "%r: i64, $e = loop (%i: i64 = %x, %k: i64 = %z, $l = $s) {\n%h: i1 = icmp.uge %k, %y\nif %h {\nexit 1, %i, $l\n} else {\nyield\n}\n"
        "%n: i64, $m = block {\n%j: i64 = add %i, %o\n%c: i1 = icmp.eq %i, %y\nif %c {\nexit 1, %j, $l\n} else {\nyield\n}\n"
        "%d: i1 = icmp.ugt %k, %i\nif %d {\nexit 1, %j, $l\n} else {\nyield\n}\nyield %k, $l\n}\n%q: i64 = add %k, %o\nnext %n, %q, $m\n}\nreturn %r, $e\n}\n";
    g_mod orig, m;
    const bool ok = load_text(&orig, text) && load_text(&m, text);
    CHECK(ok);
    if (!ok) return;
    const g_pass list[] = {{"late", false, g_pass_late, G_PASS_AFTER}, {"aegraph", false, g_pass_aegraph, G_PASS_EVERY}};
    g_pass_opts opts = {.opt_level = 1, .verify_each = true};
    g_pass_stats st;
    CHECK(g_pass_run_list(&m, list, 2, &opts, nullptr, &st) == G_OK && !st.hit_limit && st.rounds < 4);
    CHECK(count_op(&orig, G_ADD) == 2 && count_op(&m, G_ADD) == 3);
    for (uint64_t x = 0; x < 6; x++)
        for (uint64_t y = 0; y < 6; y++) CHECK(ending(&orig, "f", x, y) == ending(&m, "f", x, y));
    opts.max_rounds = 1; /* stopped before nothing changes: it comes all the same */
    const uint32_t was = count_op(&m, G_ADD);
    CHECK(g_pass_run_list(&m, list, 2, &opts, nullptr, &st) == G_OK && st.hit_limit && st.rounds == 1 && count_op(&m, G_ADD) == was);
    g_mod_free(&orig);
    g_mod_free(&m);
}

/* A check goes by the facts of an i8 and of what it is compared with exactly when no pair of values
 * they allow makes the comparison true: ranges of every kind, all ten comparisons. */
static void test_fact_ranges(void) {
    static const char *const pred[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    static const int r[][2] = {{0, 9}, {9, 9}, {10, 20}, {-5, 5}, {5, -5}, {-128, 127}, {127, -128}, {100, 127}, {-128, -100}, {200, 210}, {-1, -1}, {0, 0}};
    enum { NR = sizeof r / sizeof r[0] };
    unsigned gone = 0;
    for (size_t i = 0; i < NR; i++)
        for (size_t j = 0; j < NR; j++)
            for (size_t q = 0; q < 10; q++) {
                char text[512];
                snprintf(text, sizeof text, "gir 1 ptrbits=64\ntrap 1 \"one\" exit=1\nfunc @f(%%x: i8, %%y: i8, $s) -> (st) {\n"
                         "fact %%x lo=%d hi=%d cert=1\nfact %%y lo=%d hi=%d cert=2\n%%c: i1 = icmp.%s %%x, %%y\n$1 = trapif %%c, $s code=1\nreturn $1\n}\n",
                         r[i][0], r[i][1], r[j][0], r[j][1], pred[q]);
                bool can = false;
                uint8_t an = (uint8_t)(r[i][1] - r[i][0]), bn = (uint8_t)(r[j][1] - r[j][0]);
                for (unsigned a = 0; a <= an && !can; a++)
                    for (unsigned b = 0; b <= bn && !can; b++) {
                        uint8_t ux = (uint8_t)(r[i][0] + (int)a), uy = (uint8_t)(r[j][0] + (int)b);
                        int sx = ux < 128 ? ux : ux - 256, sy = uy < 128 ? uy : uy - 256;
                        const bool is[] = {ux == uy, ux != uy, sx < sy, sx <= sy, sx > sy, sx >= sy, ux < uy, ux <= uy, ux > uy, ux >= uy};
                        can = is[q];
                    }
                g_mod m;
                bool ok = load_text(&m, text);
                CHECK(ok);
                if (!ok) continue;
                const g_pass list[] = {{"checks", true, g_pass_checks, false}, {"facts", false, g_pass_facts, true}};
                g_pass_opts opts = {.opt_level = 1, .verify_each = true};
                g_pass_stats st;
                CHECK(g_pass_run_list(&m, list, 2, &opts, nullptr, &st) == G_OK && !st.hit_limit);
                CHECK(count_op(&m, G_FACT) == 0 && m.facts.len == 0);
                if ((count_op(&m, G_TRAPIF) == 0) == can) fprintf(stderr, "pass_test: facts: %d..%d %s %d..%d\n", r[i][0], r[i][1], pred[q], r[j][0], r[j][1]);
                CHECK((count_op(&m, G_TRAPIF) == 0) == !can);
                if (m.drops.len) {
                    const g_dropinfo *d = g_vec_at(&m.drops, 0);
                    CHECK(d->ncerts == 2 && d->cert[0] == 1 && d->cert[1] == 2);
                    gone++;
                }
                g_mod_free(&m);
            }
    CHECK(gone > 100);
}

/* The "divc" pass alone: x op d at type ty for every x of xs, against the interpreter on the
 * module as written; the division itself must be gone exactly when it can never trap. */
static void div_case(const char *ty, unsigned w, const char *op, uint64_t dhi, uint64_t dlo, bool traps, const uint64_t (*xs)[2], size_t nx) {
    char text[1024];
    int n = snprintf(text, sizeof text, "gir 1 ptrbits=64\nfunc @f(%%x: i64, %%y: i64, $s) -> (i64, st) {\n%%d: %s = const 0x", ty);
    if (dhi) n += snprintf(text + n, sizeof text - (size_t)n, "%llx%016llx\n", (unsigned long long)dhi, (unsigned long long)dlo);
    else n += snprintf(text + n, sizeof text - (size_t)n, "%llx\n", (unsigned long long)dlo);
    const char *in = w == 64 ? "%zero: i64 = const 0\n%a: i64 = add %x, %zero\n" : "%a: TY = trunc %x\n";
    const char *out = w == 64 ? "%r: i64 = add %q, %zero\n" : "%r: i64 = zext %q\n";
    if (w == 128) {
        in = "%k: i128 = const 64\n%xl: i128 = zext %x\n%xh: i128 = zext %y\n%xs: i128 = shl %xh, %k\n%a: i128 = or %xs, %xl\n";
        out = "%qs: i128 = shr.u %q, %k\n%ql: i64 = trunc %q\n%qh: i64 = trunc %qs\n%m: i64 = const 0x9e3779b97f4a7c15\n%qm: i64 = mul %qh, %m\n%r: i64 = add %ql, %qm\n";
    }
    const char *ph = strstr(in, "TY");
    if (ph) n += snprintf(text + n, sizeof text - (size_t)n, "%.*s%s%s", (int)(ph - in), in, ty, ph + 2);
    else n += snprintf(text + n, sizeof text - (size_t)n, "%s", in);
    snprintf(text + n, sizeof text - (size_t)n, "%%q: %s, $1 = %s %%a, %%d, $s\n%sreturn %%r, $1\n}\n", ty, op, out);
    g_mod orig, m;
    bool ok = load_text(&orig, text) && load_text(&m, text);
    CHECK(ok);
    if (!ok) { fprintf(stderr, "%s", text); return; }
    const g_pass list[] = {{"divc", false, g_pass_div, false}};
    g_pass_opts opts = {.opt_level = 1, .verify_each = true};
    g_pass_stats st;
    CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
    unsigned left = count_op(&m, G_DIV_S) + count_op(&m, G_DIV_U) + count_op(&m, G_REM_S) + count_op(&m, G_REM_U);
    CHECK(left == (traps ? 1u : 0u));
    for (size_t i = 0; i < nx && left == 0; i++) {
        uint64_t was = ending(&orig, "f", xs[i][0], xs[i][1]), is = ending(&m, "f", xs[i][0], xs[i][1]);
        if (was != is) fprintf(stderr, "pass_test: divc: %s %s 0x%llx, 0x%llx:%llx\n", ty, op, (unsigned long long)xs[i][0], (unsigned long long)dhi, (unsigned long long)dlo);
        CHECK(was == is);
    }
    g_mod_free(&orig);
    g_mod_free(&m);
}

/* Every divisor and dividend at 8 bits. At the wider types the dividends are the ones that decide:
 * the quotient by multiplication errs upwards, more so the larger the dividend, and the way to the
 * next whole number is least where the remainder is d - 1; so the largest such dividend on each
 * side of 0 is right only if all are. */
static void test_div_const(void) {
    static const char *const ops[] = {"div.u", "rem.u", "div.s", "rem.s"};
    static uint64_t all[256][2];
    for (unsigned i = 0; i < 256; i++) all[i][0] = i;
    for (unsigned d = 0; d < 256; d++)
        for (unsigned o = 0; o < 4; o++) div_case("i8", 8, ops[o], 0, d, d == 0 || (o >= 2 && d == 255), all, 256);
    div_case("i1", 1, "div.u", 0, 1, false, all, 2);
    div_case("i1", 1, "rem.s", 0, 1, true, all, 2); /* a signed 1 is -1 here */

    static const struct { const char *ty; unsigned w; } tys[] = {{"i16", 16}, {"i32", 32}, {"i64", 64}};
    for (size_t t = 0; t < 3; t++) {
        unsigned w = tys[t].w;
        uint64_t ones = w == 64 ? ~0ull : (1ull << w) - 1, min = 1ull << (w - 1), seed = 88172645463325252ull;
        for (unsigned i = 0; i < 400; i++) {
            seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
            uint64_t d = i < 130 ? i : i < 140 ? 0 - (uint64_t)(i - 130) : i < 150 ? min + (i - 145) : seed >> (seed % 61);
            if (i >= 150 && i < 270) d = (1ull << ((i - 150) / 3 * (w - 1) / 40)) + (i % 3) - 1;
            d &= ones;
            uint64_t mag = d >> (w - 1) ? (0 - d) & ones : d;
            uint64_t xs[24][2] = {{0}};
            size_t n = 0;
            const uint64_t ends[] = {0, 1, ones, ones - 1, min, min - 1, min + 1, d, d - 1, d + 1, 0 - d, seed};
            for (size_t k = 0; k < sizeof ends / sizeof ends[0]; k++) xs[n++][0] = ends[k];
            if (d != 0) {
                uint64_t u = ones / d * d, s = (min - 1) / mag * mag, g = min / mag * mag;
                const uint64_t deciding[] = {u, u - 1, s, s - 1, 0 - g, 1 - g, 0 - s, 1 - s};
                for (size_t k = 0; k < 8; k++) xs[n++][0] = deciding[k];
            }
            for (unsigned o = 0; o < 4; o++) div_case(tys[t].ty, w, ops[o], 0, d, d == 0 || (o >= 2 && d == ones), (const uint64_t (*)[2])xs, n);
        }
    }

    static const uint64_t wide[][2] = {{0, 0}, {1, 0}, {~0ull, ~0ull}, {0, 1ull << 63}, {1, 1ull << 63}, {~0ull, ~0ull >> 1}, {0x123456789abcdef0, 0xfedcba9876543210}, {5, ~0ull}, {0, ~0ull}};
    for (unsigned k = 0; k < 128; k++) {
        uint64_t lo = k < 64 ? 1ull << k : 0, hi = k < 64 ? 0 : 1ull << (k - 64);
        for (unsigned o = 0; o < 4; o++) {
            div_case("i128", 128, ops[o], hi, lo, false, wide, sizeof wide / sizeof wide[0]);
            if (o >= 2 && k > 0) div_case("i128", 128, ops[o], ~hi + (lo == 0), 0 - lo, false, wide, sizeof wide / sizeof wide[0]);
        }
    }
}

/* ---- short ------------------------------------------------------------------------------ */

/* Two ifs that could be joined, n blocks deep: joined while the regions still fit, and right either way. */
static void test_short_depth(void) {
    uint32_t joined = 0;
    for (uint32_t n = G_MAX_DEPTH - 8; n + 2 <= G_MAX_DEPTH; n++) {
        char text[16000];
        size_t at = (size_t)snprintf(text, sizeof text, "gir 1 ptrbits=64\nfunc @f(%%a: i64, %%b: i64, $s) -> (i64, st) {\n  %%z: i64 = const 0\n  %%o: i64 = const 1\n");
        for (uint32_t k = 0; k < n; k++) at += (size_t)snprintf(text + at, sizeof text - at, "%%w%u: i64 = block {\n", k);
        at += (size_t)snprintf(text + at, sizeof text - at,
                               "%%c: i1 = icmp.eq %%a, %%z\n%%v: i64 = if %%c {\n yield %%o\n} else {\n yield %%b\n}\n"
                               "%%q: i1 = icmp.ne %%v, %%z\n%%r: i64 = if %%q {\n yield %%a\n} else {\n yield %%o\n}\n%s", n ? "yield %r\n}\n" : "");
        for (uint32_t k = n - 1; k > 0; k--) at += (size_t)snprintf(text + at, sizeof text - at, "yield %%w%u\n}\n", k);
        snprintf(text + at, sizeof text - at, "return %%w0, $s\n}\n");
        g_mod orig, m;
        bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) continue;
        const g_pass list[] = {{"short", false, g_pass_short, false}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        joined += op_in(&m, "f", G_BLOCK) > n;
        for (uint64_t a = 0; a < 3; a++)
            for (uint64_t b = 0; b < 3; b++) CHECK(run1(&orig, "f", a, b) == run1(&m, "f", a, b));
        g_mod_free(&orig);
        g_mod_free(&m);
    }
    if (joined != 6) fprintf(stderr, "pass_test: short: joined at %u depths\n", joined);
    CHECK(joined == 6); /* all but the deepest: an arm goes two regions deeper */
}

/* ---- skip ------------------------------------------------------------------------------- */

/* @f(a, b) and the nodes it ran; ~0 when it trapped. */
static uint64_t run_steps(const g_mod *m, uint64_t a, uint64_t b, uint64_t *steps) {
    g_runner r;
    g_sym s;
    uint64_t v = ~0ull;
    if (g_run_init(&r, m) != G_OK) return v;
    if (g_mod_find_sym(m, "f", 1, &s) == G_OK) {
        g_word in[3] = {{a, 0}, {b, 0}, {0, 0}}, out[2] = {{0, 0}, {0, 0}};
        g_run_out o;
        g_run_limits lim = {100000, 0, 0};
        if (g_run_call(&r, s, in, 3, out, 2, &lim, &o) == G_OK) {
            *steps += o.steps;
            if (o.end == G_RUN_RETURNED) v = out[0].lo;
        }
    }
    g_run_free(&r);
    return v;
}

/* @f with this body, n ifs deep: right after skip alone for every a and b of xs; changed, and then shorter
 * to run on the whole (unless a block costs what it saves: few), or not. */
enum { no_change, shorter, few };

static bool skip_deep(const char *name, const char *body, uint32_t n, int changes) {
    static const uint64_t xs[] = {0, 1, 2, 3, 5, 7, 15, 25, 200, 0x7fffffffffffffff, 0x8000000000000000, ~0ull - 4, ~0ull};
    static char text[64000];
    size_t at = (size_t)snprintf(text, sizeof text, "gir 1 ptrbits=64\ntrap 1 \"t\" exit=1\nfunc @f(%%a: i64, %%b: i64, $s) -> (i64, st) {\n"
                                 "  %%z: i64 = const 0\n  %%o: i64 = const 1\n  %%w: i64 = const 2\n  %%t: i64 = const 5\n");
    for (uint32_t k = 0; k < n; k++) at += (size_t)snprintf(text + at, sizeof text - at, "%%k%u: i64 = const %u\n%%y%u: i1 = icmp.ne %%b, %%k%u\n%%d%u: i64, $d%u = if %%y%u {\n", k, 1000 + k, k, k, k, k, k);
    at += (size_t)snprintf(text + at, sizeof text - at, "%s", body);
    if (n) at += (size_t)snprintf(text + at, sizeof text - at, "yield %%r, $r\n} else {\nyield %%z, $s\n}\n");
    for (uint32_t k = n; k-- > 1;) at += (size_t)snprintf(text + at, sizeof text - at, "yield %%d%u, $d%u\n} else {\nyield %%z, $s\n}\n", k, k);
    snprintf(text + at, sizeof text - at, n ? "return %%d0, $d0\n}\n" : "return %%r, $r\n}\n");
    g_mod orig, m;
    bool ok = load_text(&orig, text) && load_text(&m, text);
    CHECK(ok);
    if (!ok) return false;
    const g_pass list[] = {{"skip", false, g_pass_skip, false}};
    g_pass_opts opts = {.opt_level = 1, .verify_each = true};
    g_pass_stats st;
    CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit && st.changed_runs <= 1);
    uint64_t s0 = 0, s1 = 0;
    bool same = true;
    for (size_t i = 0; i < sizeof xs / sizeof *xs; i++)
        for (size_t k = 0; k < sizeof xs / sizeof *xs; k++) same = run_steps(&orig, xs[i], xs[k], &s0) == run_steps(&m, xs[i], xs[k], &s1) && same;
    const bool did = st.changed_runs > 0, right = same && (n || (did == (changes != no_change) && (changes != shorter || s1 < s0)));
    if (!right) fprintf(stderr, "pass_test: skip: %s: %s, %llu nodes run, then %llu, answers %s\n", name, did ? "changed" : "not changed", (unsigned long long)s0, (unsigned long long)s1, same ? "right" : "WRONG");
    CHECK(right);
    g_mod_free(&orig);
    g_mod_free(&m);
    return did;
}

static void skip_case(const char *name, const char *body, int changes) { (void)skip_deep(name, body, 0, changes); }

static void test_skip(void) {
/* a block that gives `yes` where `ask` holds and `no` where it does not, with the state it was given */
#define ASK(v, st, ask, yes, no, from)                                                                                      \
    "  %" v ": i64, $" st " = block {\n    %c" v ": i1 = icmp." ask "\n    if %c" v " {\n      exit 1, " yes ", $" from "\n" \
    "    } else {\n      yield\n    }\n    yield " no ", $" from "\n  }\n"
#define SUM "  %r: i64 = add %p, %q\n"
#define TWO(first, second) ASK("p", "1", first, "%b", "%w", "s") ASK("q", "r", second, "%o", "%t", "1") SUM
    skip_case("one number is not another", TWO("eq %a, %z", "eq %a, %o"), shorter);
    skip_case("below 1 is below 2", TWO("ult %a, %o", "ult %a, %w"), shorter);
    skip_case("not above 5 is not above 5 from the other side", TWO("ule %a, %t", "ugt %a, %t"), shorter);
    skip_case("other numbers", TWO("eq %a, %z", "eq %b, %o"), no_change);
    skip_case("not 0 may be 1", TWO("ne %a, %z", "eq %a, %o"), few); /* the way with 0 is known */
    skip_case("above 1 may be 5 or not", TWO("ugt %a, %z", "ugt %a, %z"), shorter);
    skip_case("two values: the same order", TWO("slt %a, %b", "sge %a, %b"), shorter);
    skip_case("two values: another order", TWO("slt %a, %b", "ult %a, %b"), no_change);
    skip_case("below 0 with a sign is large without one", TWO("slt %a, %z", "ult %a, %t"), shorter);
    skip_case("below 5 with a sign may be large without one", TWO("slt %a, %t", "ult %a, %t"), shorter); /* the other way: 5 or more */
    skip_case("a chain", ASK("p", "1", "eq %a, %z", "%b", "%w", "s") ASK("q", "2", "eq %a, %o", "%p", "%t", "1") ASK("u", "3", "eq %a, %w", "%q", "%b", "2")
              ASK("v", "r", "eq %a, %t", "%u", "%p", "3") "  %x: i64 = add %p, %q\n  %y: i64 = mul %u, %v\n  %r: i64 = xor %x, %y\n", shorter);
    skip_case("a constant asked about", ASK("p", "1", "ugt %a, %b", "%z", "%b", "s") ASK("q", "r", "eq %p, %z", "%o", "%a", "1") "  %r: i64 = shl %q, %o\n", shorter);
    skip_case("a constant asked about by an if that leaves more", "  %r: i64, $r = block {\n" ASK("p", "1", "ugt %a, %b", "%z", "%b", "s")
              "    %k: i1 = icmp.eq %p, %z\n    if %k {\n      exit 1, %o, $1\n    } else {\n      yield\n    }\n    yield %t, $1\n  }\n", shorter);
    /* the answer of a comparison given as a number and asked about: its two answers go their own ways */
#define ANSWER(yes, by, cmp)                                                                                                 \
    "  %p: i64, $1 = block {\n    %c: i1 = icmp.ugt %a, %w\n    if %c {\n      %d: i1 = " cmp "\n      %e: i64 = zext %d\n      exit 1, " yes ", $s\n" \
    "    } else {\n      yield\n    }\n    yield " by ", $s\n  }\n"
    skip_case("an answer given and asked about", ANSWER("%e", "%z", "icmp.eq %b, %t") ASK("r", "r", "ne %p, %z", "%o", "%t", "1"), shorter);
    skip_case("an answer given and asked about the other way", ANSWER("%e", "%o", "icmp.slt %b, %t") ASK("r", "r", "eq %p, %z", "%a", "%b", "1"), shorter);
    skip_case("an answer given, asked about and used", ANSWER("%e", "%z", "icmp.eq %b, %t") ASK("q", "r", "ne %p, %z", "%o", "%t", "1") SUM, few);
    skip_case("an answer given as 0 or -1", "  %p: i64, $1 = block {\n    %c: i1 = icmp.ugt %a, %w\n    if %c {\n      %d: i1 = icmp.eq %b, %t\n      %e: i64 = sext %d\n      exit 1, %e, $s\n"
              "    } else {\n      yield\n    }\n    yield %z, $s\n  }\n" ASK("r", "r", "eq %p, %o", "%o", "%t", "1"), few);
    skip_case("no answer: a number", "  %p: i64, $1 = block {\n    %c: i1 = icmp.ugt %a, %w\n    if %c {\n      %e: i64 = and %b, %o\n      exit 1, %e, $s\n"
              "    } else {\n      yield\n    }\n    yield %z, $s\n  }\n" ASK("r", "r", "ne %p, %z", "%o", "%t", "1"), few);
    skip_case("two bounds", "  %p: i64, $1 = block {\n    %c: i1 = icmp.uge %a, %w\n    if %c {\n      %d: i1 = icmp.ule %a, %t\n      if %d {\n        exit 2, %b, $s\n"
              "      } else {\n        yield\n      }\n      yield\n    } else {\n      yield\n    }\n    yield %o, $s\n  }\n  %k: i64 = const 7\n" ASK("q", "r", "ult %a, %k", "%o", "%t", "1") SUM, shorter);
    /* a value computed from what the first gives, asked for after the second, is there on no other way */
    skip_case("a value between, asked for later", ASK("p", "1", "eq %a, %z", "%b", "%w", "s") "  %m: i64 = mul %p, %p\n" ASK("q", "r", "eq %a, %o", "%o", "%t", "1") "  %r: i64 = add %m, %q\n", no_change);
    skip_case("a value between, asked for in the second", ASK("p", "1", "eq %a, %z", "%b", "%w", "s") "  %m: i64 = mul %p, %p\n" ASK("q", "r", "eq %a, %o", "%m", "%t", "1") SUM, shorter);
    skip_case("a value between, of the second arm it goes to", ASK("p", "1", "eq %a, %z", "%b", "%w", "s") "  %m: i64 = mul %p, %p\n" ASK("q", "r", "eq %a, %o", "%o", "%m", "1") SUM, no_change);
    skip_case("a value between, of others", ASK("p", "1", "eq %a, %z", "%b", "%w", "s") "  %m: i64 = mul %a, %b\n" ASK("q", "r", "eq %a, %o", "%o", "%t", "1") "  %x: i64 = add %m, %q\n  %r: i64 = xor %x, %p\n", shorter);
    skip_case("a trap between", ASK("p", "1", "eq %a, %z", "%b", "%w", "s") "  %m: i1 = icmp.eq %p, %t\n  $2 = trapif %m, $1 code=1\n" ASK("q", "r", "eq %a, %o", "%o", "%t", "2") SUM, no_change);
    skip_case("a trap in the arm it goes to", ASK("p", "1", "eq %a, %z", "%b", "%w", "s") "  %q: i64, $r = block {\n    %c: i1 = icmp.eq %a, %o\n    if %c {\n      exit 1, %o, $1\n"
              "    } else {\n      yield\n    }\n    %m: i1 = icmp.eq %p, %t\n    $2 = trapif %m, $1 code=1\n    yield %t, $2\n  }\n" SUM, no_change);
    /* every way knows that a is not 1, and the arm has work to do */
    skip_case("one answer whichever way", "  %p: i64, $1 = block {\n    %c: i1 = icmp.eq %a, %z\n    if %c {\n      exit 1, %b, $s\n    } else {\n      yield\n    }\n    %d: i1 = icmp.eq %a, %w\n"
              "    if %d {\n      yield\n    } else {\n      return %t, $s\n    }\n    yield %w, $s\n  }\n  %q: i64, $r = block {\n    %e: i1 = icmp.eq %a, %o\n    if %e {\n      exit 1, %o, $1\n"
              "    } else {\n      yield\n    }\n    %m: i1 = icmp.eq %p, %t\n    $2 = trapif %m, $1 code=1\n    yield %t, $2\n  }\n" SUM, shorter);
    skip_case("asked again inside", "  %r: i64, $r = block {\n    %c: i1 = icmp.eq %a, %z\n    if %c {\n      %d: i1 = icmp.ult %a, %t\n      if %d {\n        exit 2, %b, $s\n      } else {\n        yield\n      }\n"
              "      exit 1, %o, $s\n    } else {\n      yield\n    }\n    yield %w, $s\n  }\n", shorter);
    skip_case("asked again after one arm returned", "  %c: i1 = icmp.eq %a, %z\n  if %c {\n    return %b, $s\n  } else {\n    yield\n  }\n" ASK("r", "r", "eq %a, %z", "%o", "%t", "s"), shorter);
    skip_case("out of a loop", "  %p: i64, $1 = loop (%i: i64 = %z, $l = $s) {\n    %c: i1 = icmp.uge %i, %t\n    if %c {\n      exit 1, %z, $l\n    } else {\n      yield\n    }\n    %e: i1 = icmp.eq %i, %a\n    if %e {\n"
              "      exit 1, %b, $l\n    } else {\n      yield\n    }\n    %j: i64 = add %i, %o\n    next %j, $l\n  }\n" ASK("q", "r", "eq %p, %z", "%o", "%a", "1") SUM, no_change); /* loops are left alone */
    skip_case("out of a loop in a block", "  %p: i64, $1 = block {\n    loop (%i: i64 = %z) {\n      %c: i1 = icmp.uge %i, %t\n      if %c {\n        exit 2, %z, $s\n      } else {\n        yield\n      }\n      %e: i1 = icmp.eq %i, %a\n"
              "      if %e {\n        exit 2, %b, $s\n      } else {\n        yield\n      }\n      %j: i64 = add %i, %o\n      next %j\n    }\n    trap $s code=1\n  }\n" ASK("q", "r", "eq %p, %z", "%o", "%a", "1") SUM, shorter);
    /* a block goes round both while the regions still fit */
    uint32_t did = 0;
    for (uint32_t n = G_MAX_DEPTH - 6; n + 2 <= G_MAX_DEPTH; n++) did += skip_deep("deep", TWO("eq %a, %z", "eq %a, %o"), n, shorter);
    if (did != 4) fprintf(stderr, "pass_test: skip: changed at %u depths\n", did);
    CHECK(did == 4);
#undef ASK
#undef SUM
#undef TWO
}

/* ---- merge ------------------------------------------------------------------------------ */

/* The values the loops of @f go round with, and those its regions give; states are not counted. */
static void count_merges(const g_mod *m, uint32_t *params, uint32_t *results) {
    *params = *results = 0;
    for (uint32_t v = 0; v < m->vals.len; v++) {
        const g_valinfo *vi = g_mod_val(m, (g_val){v});
        if (vi->ty == G_TY_ST) continue;
        if (vi->def == G_VD_PARAM) *params += g_mod_rgn(m, (g_region){vi->at})->parent != G_NONE;
        else *results += g_mod_node(m, (g_node){vi->at})->nsub > 0;
    }
}

static void merge_case(const char *body, uint32_t params, uint32_t results) {
    char text[4000];
    snprintf(text, sizeof text, "gir 1 ptrbits=64\ntrap 1 \"never\" exit=1\nfunc @f(%%a: i64, %%b: i64, $s) -> (i64, st) {\n  %%z: i64 = const 0\n  %%o: i64 = const 1\n%s}\n", body);
    g_mod orig, m;
    bool ok = load_text(&orig, text) && load_text(&m, text);
    CHECK(ok);
    if (!ok) return;
    const g_pass list[] = {{"merge", false, g_pass_merge, false}};
    g_pass_opts opts = {.opt_level = 1, .verify_each = true};
    g_pass_stats st;
    CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit && st.changed_runs <= 1);
    uint32_t p, r;
    count_merges(&m, &p, &r);
    if (p != params || r != results) fprintf(stderr, "pass_test: merge: %u parameters, %u results left of\n%s", p, r, body);
    CHECK(p == params && r == results);
    for (uint64_t a = 0; a < 5; a++)
        for (uint64_t b = 0; b < 5; b++) CHECK(run1(&orig, "f", a, b) == run1(&m, "f", a, b));
    g_mod_free(&orig);
    g_mod_free(&m);
}

static void test_merge(void) {
#define ROUND(more, init, out, next)                                                                                     \
    "  %r: i64, %u: i64, $e = loop (%i: i64 = %z, %p: i64 = " init ", $l = $s) {\n    %c: i1 = icmp.ult %i, %a\n"        \
    "    if %c {\n      yield\n    } else {\n      exit 1, " out ", $l\n    }\n    %j: i64 = add %i, %o\n" more "    next %j, " next ", $l\n  }\n" \
    "  %q: i64 = shl %r, %o\n  %w: i64 = add %q, %u\n  return %w, $e\n"
    merge_case(ROUND("", "%b", "%i, %p", "%p"), 1, 1);                        /* p never changes, nor does what it gives */
    merge_case(ROUND("", "%b", "%i, %p", "%b"), 1, 1);                        /* its first value given again by name */
    merge_case(ROUND("", "%b", "%i, %p", "%o"), 2, 2);                        /* another value from the second round on */
    merge_case(ROUND("", "%b", "%i, %i", "%p"), 1, 2);                        /* a result made in the last round is not seen outside */
    merge_case(ROUND("    %x: i64 = if %c {\n      yield %p\n    } else {\n      yield %p\n    }\n", "%b", "%i, %p", "%x"), 1, 1); /* through an if */
    merge_case(ROUND("    %x: i64 = if %c {\n      yield %p\n    } else {\n      yield %o\n    }\n", "%b", "%i, %p", "%x"), 2, 3); /* one arm gives another: run with a >= 1 both ways differ in name only */
    merge_case(ROUND("    %x: i64 = block {\n      %y: i64 = add %b, %z\n      yield %y\n    }\n", "%b", "%i, %p", "%x"), 2, 3); /* made in the block */
    /* a counter that only counts goes with what is made of it, unless something asks for that */
    merge_case(ROUND("    %t: i64 = shl %p, %o\n    %x: i64 = add %t, %o\n", "%b", "%i, %a", "%x"), 1, 1);
    merge_case(ROUND("    %t: i64 = shl %p, %o\n    %x: i64 = add %t, %o\n", "%b", "%i, %p", "%x"), 2, 2);
    merge_case(ROUND("    %x: i64 = if %c {\n      %t: i64 = add %p, %o\n      yield %t\n    } else {\n      yield %b\n    }\n", "%b", "%i, %a", "%x"), 1, 1);
    merge_case("  %r: i64, $e = loop (%i: i64 = %z, %p: i64 = %b, $l = $s) {\n    %c: i1 = icmp.ult %i, %a\n    if %c {\n      yield\n    } else {\n      exit 1, %i, $l\n    }\n"
               "    %j: i64 = add %i, %o\n    %h: i64 = add %p, %o\n    %t: i1 = icmp.eq %h, %z\n    $k = trapif %t, $l code=1\n    next %j, %h, $k\n  }\n  return %r, $e\n", 2, 1); /* a check asks */
#undef ROUND
    /* round two loops: neither ever changes it, each has it from the other */
    merge_case("  %r: i64, $e = loop (%i: i64 = %z, %p: i64 = %b, $l = $s) {\n    %k: i64, $m = loop (%h: i64 = %p, %g: i64 = %z, $n = $l) {\n"
               "      %d: i1 = icmp.ult %g, %h\n      if %d {\n        yield\n      } else {\n        exit 1, %h, $n\n      }\n"
               "      %t: i64 = add %g, %o\n      next %h, %t, $n\n    }\n    %c: i1 = icmp.ult %i, %a\n    if %c {\n      yield\n    } else {\n      %v: i64 = add %i, %k\n"
               "      exit 1, %v, $m\n    }\n    %j: i64 = add %i, %o\n    next %j, %k, $m\n  }\n  return %r, $e\n", 2, 1);
    /* two that change places every round start alike and stay two: each is given the other */
    merge_case("  %r: i64, $e = loop (%i: i64 = %z, %p: i64 = %b, %q: i64 = %o, $l = $s) {\n    %c: i1 = icmp.ult %i, %a\n    if %c {\n      yield\n    } else {\n"
               "      exit 1, %p, $l\n    }\n    %j: i64 = add %i, %o\n    next %j, %q, %p, $l\n  }\n  return %r, $e\n", 3, 1);
    /* an exit through two regions, and a switch */
    merge_case("  %r: i64, %u: i64 = block {\n    %x: i64 = switch %a {\n    case 1 {\n      yield %b\n    }\n    case 2 {\n      exit 1, %o, %a\n    }\n    default {\n      yield %b\n    }\n    }\n"
               "    yield %x, %a\n  }\n  %w: i64 = mul %r, %u\n  return %w, $s\n", 0, 1);
}

/* The "fill" pass: %f writes into the middle of 160 bytes, which @d puts together after; `sets`: memsets there after. */
static void test_fill(void) {
    static const struct { const char *what, *body; uint32_t sets; } t[] = {
        {"words of 0", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 1},
        {"bytes", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%q: ptr = ptradd %p, %i\n$m = store %q, %b7, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 1},
        {"words of -1, by a product", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = mul %i, %eight\n%q: ptr = ptradd %p, %d\n$m = store %q, %ones, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 1},
        {"the question the other way round", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n%c: i1 = icmp.uge %i, %n\nif %c {\nexit 1, %i, $l\n} else {\nyield\n}\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\n%j: i64 = add %i, %one\nnext %j, $m\n}\n", 1},
        {"n above i", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ugt %n, %i\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 1},
        {"i is not n", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ne %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 1},
        {"i is n", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n%c: i1 = icmp.eq %n, %i\nif %c {\nexit 1, %i, $l\n} else {\nyield\n}\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\n%j: i64 = add %i, %one\nnext %j, $m\n}\n", 1},
        {"a place past p", "%p1: ptr = ptradd %p, %eight\n%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p1, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 1},
        {"a value of before given after", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %x, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 1},
        {"i at most n", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ule %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"i below n with a sign", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.slt %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"from 1", "%r: i64, $e = loop (%i: i64 = %one, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"two at a time", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %two\nnext %j, $g\n}\n", 0},
        {"bytes that differ", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %one\n%q: ptr = ptradd %p, %d\n$m = store %q, %b16, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"the counter stored", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %i, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"volatile", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1 volatile\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"places apart", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %b7, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"places over each other", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%q: ptr = ptradd %p, %i\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"two writes", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$k = store %q, %z, $l align=1\n$m = store %p, %one, $k align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"a read as well", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n%v: i64, $k = load %p, $l align=1\n$m = store %q, %z, $k align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"a check as well", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n%v: i1 = icmp.eq %i, %three\n$k = trapif %v, $l code=1\n$m = store %q, %z, $k align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"a write on the way out", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\n$k = store %p, %one, $l align=1\nexit 1, %i, $k\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"a place that moves", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n$g = block {\n%c: i1 = icmp.ult %i, %n\nif %c {\n%h: ptr = ptradd %p, %i\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %h, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
        {"another number compared", "%r: i64, $e = loop (%i: i64 = %z, $l = $b) {\n%h: i64 = sub %n, %i\n$g = block {\n%c: i1 = icmp.ult %i, %h\nif %c {\n%d: i64 = shl %i, %three\n%q: ptr = ptradd %p, %d\n$m = store %q, %z, $l align=1\nexit 1, $m\n} else {\nyield\n}\nexit 1, %i, $l\n}\n%j: i64 = add %i, %one\nnext %j, $g\n}\n", 0},
    };
    for (size_t k = 0; k < 2 * sizeof t / sizeof t[0]; k++) {
        const size_t c = k / 2;
        const bool own = k % 2; /* with a memset of the module's own */
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"three\" exit=9\n%s"
                 "func @f(%%p: ptr, %%n: i64, %%x: i64, $s) -> (i64, st) {\n%%z: i64 = const 0\n%%one: i64 = const 1\n%%two: i64 = const 2\n"
                 "%%three: i64 = const 3\n%%eight: i64 = const 8\n%%ones: i64 = const -1\n%%b7: i8 = const 7\n%%b16: i16 = const 0x102\n$b = store %%p, %%x, $s align=1\n%s"
                 "return %%r, $e\n}\n"
                 "func @d(%%n: i64, %%x: i64, $s) -> (i64, st) {\n  %%o: ptr, $a = slot $s size=160 align=8\n  %%z: i64 = const 0\n  %%one: i64 = const 1\n"
                 "  %%k16: i64 = const 16\n  %%k31: i64 = const 31\n  %%len: i64 = const 160\n  %%by: i8 = const 0x55\n  $b = memset %%o, %%by, %%len, $a\n  %%p: ptr = ptradd %%o, %%k16\n"
                 "  %%r: i64, $c = call @f(%%p, %%n, %%x, $b)\n"
                 "  %%h: i64, $e = loop (%%i: i64 = %%z, %%a: i64 = %%r, $l = $c) {\n    %%q: i1 = icmp.uge %%i, %%len\n    if %%q {\n      exit 1, %%a, $l\n    } else {\n      yield\n    }\n"
                 "    %%at: ptr = ptradd %%o, %%i\n    %%v8: i8, $m = load %%at, $l align=1\n    %%v: i64 = zext %%v8\n    %%a1: i64 = mul %%a, %%k31\n    %%a2: i64 = add %%a1, %%v\n"
                 "    %%j: i64 = add %%i, %%one\n    next %%j, %%a2, $m\n  }\n  return %%h, $e\n}\n",
                 own ? "func @memset(%p: ptr, %v: i32, %n: i64, $s) -> (ptr, st) {\n  return %p, $s\n}\n" : "", t[c].body);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: fill: %s\n", t[c].what); continue; }
        const g_pass list[] = {{"fill", false, g_pass_fill, G_PASS_EVERY}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        const uint32_t sets = op_in(&m, "f", G_MEMSET), want_sets = own ? 0 : t[c].sets;
        if (sets != want_sets) fprintf(stderr, "pass_test: fill: %s: %u memsets, want %u\n", t[c].what, sets, want_sets);
        CHECK(sets == want_sets && op_in(&m, "f", G_LOOP) == 1 - sets);
        for (uint64_t n = 0; n < 8; n++) {
            const uint64_t want = ending(&orig, "d", n, 5), got = ending(&m, "d", n, 5);
            if (got != want) fprintf(stderr, "pass_test: fill: %s: %llu rounds: %llx, want %llx\n", t[c].what, (unsigned long long)n, (unsigned long long)got, (unsigned long long)want);
            CHECK(got == want);
        }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* A function called from one place alone goes there up to 150 nodes, and one that calls itself takes what a loop takes.
 * @big has 81 nodes, @mid 41; `left`: the calls that stay in @top. */
static void test_inline_once(void) {
    static const struct { const char *what, *decls, *top; uint32_t left; } t[] = {
        {"one place", "", "%a: i64, $1 = call @big(%x, $s)\n%r: i64, $r = call @leaf(%a, $1)\n", 0},
        {"two places", "", "%a: i64, $1 = call @big(%x, $s)\n%r: i64, $r = call @big(%a, $1)\n", 2},
        {"the other place is in another function", "func @other(%x: i64, $s) -> (i64, st) export {\n%a: i64, $1 = call @big(%x, $s)\nreturn %a, $1\n}\n",
         "%r: i64, $r = call @big(%x, $s)\n", 1},
        {"the other place is never reached", "func @other(%x: i64, $s) -> (i64, st) {\n%a: i64, $1 = call @big(%x, $s)\nreturn %a, $1\n}\n",
         "%r: i64, $r = call @big(%x, $s)\n", 0},
        {"its address is taken", "", "%f: ptr = symaddr @big\n%a: i64, $1 = call @big(%x, $s)\n%p: ptr, $2 = slot $1 size=8 align=8\n$3 = store %p, %f, $2 align=8 volatile\n%r: i64 = add %a, %x\n$r = store %p, %f, $3 align=8 volatile\n", 1},
        {"it calls itself through the caller", "", "%z: i64 = const 0\n%one: i64 = const 1\n%c: i1 = icmp.ule %x, %one\n%r: i64, $r = if %c {\nyield %z, $s\n} else {\n%h: i64 = shr.u %x, %one\n%v: i64, $1 = call @top(%h, $s)\n"
         "%w: i64, $2 = call @mid(%v, $1)\n%u: i64, $3 = call @mid(%w, $2)\nyield %u, $3\n}\n", 1},
        {"no loop and no recursion", "", "%a: i64, $1 = call @mid(%x, $s)\n%r: i64, $r = call @mid(%a, $1)\n", 2},
        {"slots stay out of a recursion", "", "%z: i64 = const 0\n%one: i64 = const 1\n%c: i1 = icmp.ule %x, %one\n%r: i64, $r = if %c {\nyield %z, $s\n} else {\n%h: i64 = shr.u %x, %one\n%v: i64, $1 = call @top(%h, $s)\n"
         "%w: i64, $2 = call @slots(%v, $1)\nyield %w, $2\n}\n", 2},
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        static char text[16384];
        size_t n = (size_t)snprintf(text, sizeof text, "gir 1 ptrbits=64\nfunc @leaf(%%x: i64, $s) -> (i64, st) {\n  return %%x, $s\n}\n");
        for (int f = 0; f < 3; f++) {
            n += (size_t)snprintf(text + n, sizeof text - n, "func @%s(%%v0: i64, $s) -> (i64, st) {\n  %%k: i64 = const 0x9e3779b97f4a7c15\n", f == 0 ? "big" : f == 1 ? "mid" : "slots");
            const int ops = f == 0 ? 80 : f == 1 ? 40 : 30;
            for (int i = 0; i < ops; i++) n += (size_t)snprintf(text + n, sizeof text - n, "  %%v%d: i64 = %s %%v%d, %%%s\n", i + 1, i % 2 ? "xor" : "mul", i, i % 2 ? "v0" : "k");
            if (f == 2) n += (size_t)snprintf(text + n, sizeof text - n, "  %%p: ptr, $a = slot $s size=64 align=8\n  $b = store %%p, %%v%d, $a align=8 volatile\n  return %%v%d, $b\n}\n", ops, ops);
            else n += (size_t)snprintf(text + n, sizeof text - n, "  return %%v%d, $s\n}\n", ops);
        }
        snprintf(text + n, sizeof text - n, "%sfunc @top(%%x: i64, $s) -> (i64, st) export {\n%sreturn %%r, $r\n}\n", t[k].decls, t[k].top);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: once: %s\n", t[k].what); continue; }
        inline_only(&m);
        const uint32_t left = op_in(&m, "top", G_CALL);
        if (left != t[k].left) fprintf(stderr, "pass_test: once: %s: %u calls left, want %u\n", t[k].what, left, t[k].left);
        CHECK(left == t[k].left);
        if (!strstr(t[k].what, "address"))
            for (uint64_t x = 0; x < 40; x += 3) CHECK(run1(&orig, "top", x, 0) == run1(&m, "top", x, 0));
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* A small function with two or three calls of itself is copied into itself: `left`: its calls of itself then. */
static void test_inline_self(void) {
    static const struct { const char *what; int calls, more; const char *extra; bool tail; uint32_t left; } t[] = {
        {"two calls, small", 2, 0, "", false, 8},
        {"two calls, larger", 2, 20, "", false, 4},
        {"two calls, too large", 2, 40, "", false, 2},
        {"three calls, small", 3, 0, "", false, 9},
        {"one call", 1, 0, "", false, 1},
        {"four calls", 4, 0, "", false, 4},
        {"slots", 2, 0, "%p: ptr, $a = slot $c size=8 align=8\n$b = store %p, %x, $a align=8 volatile\n", false, 2},
        {"a tail call of itself", 2, 0, "", true, 2},
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        static char text[16384];
        size_t n = (size_t)snprintf(text, sizeof text,
                                    "gir 1 ptrbits=64\ntrap 1 \"big\" exit=1\nfunc @f(%%x: i64, $s) -> (i64, st) {\n%%one: i64 = const 1\n%%three: i64 = const 3\n%%lim: i64 = const 900\n"
                                    "%%b: i1 = icmp.ugt %%x, %%lim\n$c = trapif %%b, $s code=1\n%%d: i1 = icmp.ule %%x, %%one\nif %%d {\nreturn %%x, $c\n} else {\nyield\n}\n%%v0: i64 = add %%x, %%three\n%s",
                                    t[k].extra);
        for (int i = 0; i < t[k].more; i++) n += (size_t)snprintf(text + n, sizeof text - n, "%%v%d: i64 = %s %%v%d, %%%s\n", i + 1, i % 2 ? "xor" : "mul", i, i % 2 ? "x" : "v0");
        n += (size_t)snprintf(text + n, sizeof text - n, "%%r0: i64 = add %%v%d, %%one\n", t[k].more);
        char state[16];
        snprintf(state, sizeof state, "%s", *t[k].extra ? "b" : "c");
        for (int i = 0; i < t[k].calls; i++) {
            n += (size_t)snprintf(text + n, sizeof text - n, "%%k%d: i64 = const %d\n%%a%d: i64 = div.u.nt %%x, %%k%d\n%%c%d: i64, $t%d = call @f(%%a%d, $%s)\n%%r%d: i64 = xor %%r%d, %%c%d\n",
                                  i, i + 2, i, i, i, i, i, state, i + 1, i, i);
            snprintf(state, sizeof state, "t%d", i);
        }
        if (t[k].tail) {
            n += (size_t)snprintf(text + n, sizeof text - n, "%%y: i64 = shr.u %%r%d, %%three\n%%m: i64 = and %%y, %%one\n", t[k].calls);
            snprintf(text + n, sizeof text - n, "tailcall @f(%%m, $t%d)\n}\n", t[k].calls - 1);
        } else snprintf(text + n, sizeof text - n, "return %%r%d, $t%d\n}\n", t[k].calls, t[k].calls - 1);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: self: %s\n%s", t[k].what, text); continue; }
        inline_only(&m); /* until nothing changes: a second round must not copy again */
        const uint32_t left = op_in(&m, "f", G_CALL);
        if (left != t[k].left) fprintf(stderr, "pass_test: self: %s: %u calls left, want %u\n", t[k].what, left, t[k].left);
        CHECK(left == t[k].left);
        for (uint64_t x = 0; x < 1000; x += x < 40 ? 1 : 61) CHECK(run1(&orig, "f", x, 0) == run1(&m, "f", x, 0)); /* past 900 it traps */
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* The "late" pass: `moved`: whether %j goes to the ways out that ask for it. */
static void test_late(void) {
    static const struct { const char *what, *body; bool moved; } t[] = {
        {"one way out", "%r: i64, $r = block {\nif %c {\nexit 1, %j, $s\n} else {\nyield\n}\nyield %x, $s\n}\n", true},
        {"two ways out, one twice", "%r1: i64, %r2: i64, $r = block {\nif %c {\nexit 1, %j, %j, $s\n} else {\nyield\n}\n%d: i1 = icmp.ugt %x, %j0\nif %d {\nexit 1, %x, %j, $s\n} else {\nyield\n}\nyield %x, %one, $s\n}\n%r: i64 = add %r1, %r2\n", true},
        {"asked for besides", "%r1: i64, $r = block {\nif %c {\nexit 1, %j, $s\n} else {\nyield\n}\nyield %x, $s\n}\n%r: i64 = mul %r1, %j\n", false},
        {"asked for besides, before", "%k: i64 = mul %j, %j\n%r1: i64, $r = block {\nif %c {\nexit 1, %j, $s\n} else {\nyield\n}\nyield %x, $s\n}\n%r: i64 = mul %r1, %k\n", false},
        {"a way out inside a loop", "%r: i64, $r = loop (%i: i64 = %zero, $l = $s) {\n%d: i1 = icmp.uge %i, %x\nif %d {\nexit 1, %j, $l\n} else {\nyield\n}\n%n: i64 = add %i, %one\nnext %n, $l\n}\n", false},
        {"more ways than a few", "%r: i64, $r = block {\nif %c {\nexit 1, %j, $s\n} else {\nyield\n}\n%d1: i1 = icmp.eq %x, %one\nif %d1 {\nexit 1, %j, $s\n} else {\nyield\n}\n%d2: i1 = icmp.eq %x, %three\nif %d2 {\nexit 1, %j, $s\n} else {\nyield\n}\n"
         "%d3: i1 = icmp.eq %x, %five\nif %d3 {\nexit 1, %j, $s\n} else {\nyield\n}\n%d4: i1 = icmp.eq %x, %zero\nif %d4 {\nexit 1, %j, $s\n} else {\nyield\n}\nyield %x, $s\n}\n", false},
        {"a round of a loop of its own", "%r: i64, $r = loop (%i: i64 = %x, $l = $s) {\n%n: i64 = sub %i, %one\n%g: i64 = block {\n%d: i1 = icmp.ule %i, %five\nif %d {\nexit 2, %i, $l\n} else {\nyield\n}\n%h: i1 = icmp.eq %i, %three\nif %h {\nexit 1, %i\n} else {\nyield\n}\nyield %n\n}\nnext %g, $l\n}\n", true},
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\nfunc @f(%%x: i64, %%y: i64, $s) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%three: i64 = const 3\n%%five: i64 = const 5\n"
                 "%%c: i1 = icmp.ult %%x, %%y\n%%j0: i64 = and %%y, %%five\n%%j: i64 = add %%y, %%three\n%sreturn %%r, $r\n}\n", t[k].body);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: late: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"late", false, g_pass_late, G_PASS_LAST}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        if ((st.changed_runs > 0) != t[k].moved) fprintf(stderr, "pass_test: late: %s: %s\n", t[k].what, t[k].moved ? "not moved" : "moved");
        CHECK((st.changed_runs > 0) == t[k].moved);
        for (uint64_t x = 0; x < 12; x++)
            for (uint64_t y = 0; y < 12; y += 3) {
                const uint64_t want = run1(&orig, "f", x, y);
                CHECK(want != ~0ull && run1(&m, "f", x, y) == want);
            }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* The pass "lanes" alone. Each loop goes over rows at %d, %a and %b, %a being %x bytes from %d: its rounds and what it
 * leaves are to be the same, however many and wherever the rows lie. `way`: L lanes, C a memcpy, - left alone. */
static void test_lanes(void) {
#define TOP "%q: i1 = icmp.uge %i, %n\nif %q {\nexit 1, %i, %g, $l\n} else {\nyield\n}\n"
#define READ(v, row) "%p" v ": ptr = ptradd " row ", %i\n%" v ": i8, $" v " = load %p" v ", "
#define WRITE(v, st) "%pd: ptr = ptradd %d, %i\n$w = store %pd, " v ", " st " align=1\n"
#define GO(g, st) "%j: i64 = add %i, %one\nnext %j, " g ", " st "\n"
    static const struct { const char *what, *begin, *body; char way; } t[] = {
        {"one row with another", nullptr, TOP READ("u", "%a") "$l align=1\n" READ("v", "%b") "$u align=1\n%e: i8 = xor %u, %v\n" WRITE("%e", "$v") GO("%g", "$w"), 'L'},
        {"a row and a number", nullptr, TOP READ("u", "%d") "$l align=1\n%e: i8 = add %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"a row less another", nullptr, TOP READ("u", "%a") "$l align=1\n" READ("v", "%b") "$u align=1\n%u6: i64 = zext %u\n%v6: i64 = zext %v\n%e6: i64 = sub %u6, %v6\n%e: i8 = trunc %e6\n" WRITE("%e", "$v") GO("%g", "$w"), 'L'},
        {"a row copied", nullptr, TOP READ("u", "%a") "$l align=1\n" WRITE("%u", "$u") GO("%g", "$w"), 'C'},
        {"a row copied by way of a wider number", nullptr, TOP READ("u", "%a") "$l align=1\n%u6: i64 = zext %u\n%e: i8 = trunc %u6\n" WRITE("%e", "$u") GO("%g", "$w"), 'C'},
        {"one number written", nullptr, TOP WRITE("%k8", "$l") GO("%g", "$w"), 'L'},
        {"all or-ed", nullptr, TOP READ("u", "%a") "$l align=1\n%u6: i64 = zext %u\n%h: i64 = or %g, %u6\n" GO("%h", "$u"), 'L'},
        {"all xor-ed", nullptr, TOP READ("u", "%a") "$l align=1\n%u6: i64 = zext %u\n%h: i64 = xor %u6, %g\n" GO("%h", "$u"), 'L'},
        {"what differs, or-ed", nullptr, TOP READ("u", "%a") "$l align=1\n" READ("v", "%b") "$u align=1\n%e: i8 = xor %u, %v\n%u6: i64 = zext %e\n%h: i64 = or %g, %u6\n" GO("%h", "$v"), 'L'},
        {"words added up", nullptr, TOP "%i8: i64 = shl %i, %three\n%pu: ptr = ptradd %a, %i8\n%u: i64, $u = load %pu, $l align=1\n%h: i64 = add %g, %u\n" GO("%h", "$u"), 'L'},
        {"words and a number", nullptr, TOP "%i8: i64 = mul %i, %eight\n%pu: ptr = ptradd %a, %i8\n%u: i64, $u = load %pu, $l align=1\n%e: i64 = and %u, %k\n%pd: ptr = ptradd %d, %i8\n$w = store %pd, %e, $u align=1\n" GO("%g", "$w"), 'L'},
        {"halves of words", nullptr, TOP "%i8: i64 = shl %i, %one\n%pu: ptr = ptradd %a, %i8\n%u: i16, $u = load %pu, $l align=1\n%k16: i16 = trunc %k\n%e: i16 = add %u, %k16\n%pd: ptr = ptradd %d, %i8\n$w = store %pd, %e, $u align=1\n" GO("%g", "$w"), 'L'},
        {"a check that comes later", nullptr, TOP "%c: i1 = icmp.uge %i, %k19\n$c = trapif %c, $l code=1\n" READ("u", "%a") "$c align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"a sum checked", nullptr, TOP "%o: i64, %v: i1 = addo.u %i, %z\n$c = trapif %v, $l code=1\n" READ("u", "%a") "$c align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"until a sum passes 2^64", nullptr, TOP "%m21: i64 = const -21\n%o: i64, %v: i1 = addo.u %i, %m21\nif %v {\nexit 1, %o, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"a sum from a number on", nullptr, TOP "%o: i64, %v: i1 = addo.u %i, %k19\n$c = trapif %v, $l code=1\n%y: i1 = icmp.uge %o, %k40\n$y = trapif %y, $c code=2\n" READ("u", "%a") "$y align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"a condition that does not change", nullptr, TOP "%c: i1 = icmp.ugt %x, %k19\nif %c {\nexit 1, %one, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"up to and with n", nullptr, "%q: i1 = icmp.ugt %i, %n\nif %q {\nexit 1, %i, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"until i is n", nullptr, "%q: i1 = icmp.eq %n, %i\nif %q {\nexit 1, %i, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"below n with a sign", nullptr, "%q: i1 = icmp.sge %i, %n\nif %q {\nexit 1, %i, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"n that falls", "%g", "%q: i1 = icmp.eq %g, %z\nif %q {\nexit 1, %i, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") "%h: i64 = sub %g, %one\n" GO("%h", "$w"), 'L'},
        {"twenty of them", nullptr, "%q: i1 = icmp.uge %i, %k20\nif %q {\nexit 1, %i, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), 'L'},
        {"three of them", nullptr, "%q: i1 = icmp.uge %i, %three\nif %q {\nexit 1, %i, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), '-'},
        {"the byte after", nullptr, TOP "%i1: i64 = add %i, %one\n%pu: ptr = ptradd %d, %i1\n%u: i8, $u = load %pu, $l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), '-'},
        {"bytes added up", nullptr, TOP READ("u", "%a") "$l align=1\n%u6: i64 = zext %u\n%h: i64 = add %g, %u6\n" GO("%h", "$u"), '-'},
        {"all and-ed with zeros above", nullptr, TOP READ("u", "%a") "$l align=1\n%u6: i64 = zext %u\n%h: i64 = and %g, %u6\n" GO("%h", "$u"), '-'},
        {"with its sign", nullptr, TOP READ("u", "%a") "$l align=1\n%u6: i64 = sext %u\n%h: i64 = or %g, %u6\n" GO("%h", "$u"), '-'},
        {"a product", nullptr, TOP READ("u", "%a") "$l align=1\n%e: i8 = mul %u, %u\n" WRITE("%e", "$u") GO("%g", "$w"), '-'},
        {"the counter written", nullptr, TOP "%e: i8 = trunc %i\n" WRITE("%e", "$l") GO("%g", "$w"), '-'},
        {"every other byte", nullptr, TOP "%i2: i64 = shl %i, %one\n%pu: ptr = ptradd %a, %i2\n%u: i8, $u = load %pu, $l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), '-'},
        {"what was gathered written", nullptr, TOP READ("u", "%a") "$l align=1\n%u6: i64 = zext %u\n%h: i64 = xor %g, %u6\n%e: i8 = trunc %h\n" WRITE("%e", "$u") GO("%h", "$w"), '-'},
        {"until a byte is 0", nullptr, TOP READ("u", "%a") "$l align=1\n%c: i1 = icmp.eq %u, %z8\nif %c {\nexit 1, %i, %g, $u\n} else {\nyield\n}\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), '-'},
        {"volatile", nullptr, TOP READ("u", "%a") "$l align=1 volatile\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), '-'},
        {"a condition no round has", nullptr, TOP "%c: i1 = icmp.eq %one, %one\nif %c {\nexit 1, %one, %g, $l\n} else {\nyield\n}\n" READ("u", "%a") "$l align=1\n%e: i8 = xor %u, %k8\n" WRITE("%e", "$u") GO("%g", "$w"), '-'},
    };
    static const char *const at[] = {"0", "5", "-5", "16", "-1", "190"};
    enum { AT = sizeof at / sizeof at[0] };
    for (size_t c = 0; c < (AT + 1) * sizeof t / sizeof t[0]; c++) {
        const size_t k = c / (AT + 1), far = c % (AT + 1);
        const bool own = far == AT; /* with a memcpy of the module's own */
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"one\" exit=9\ntrap 2 \"two\" exit=9\n%s"
                 "func @f(%%d: ptr, %%a: ptr, %%b: ptr, %%n: i64, %%k: i64, %%x: i64, $s) -> (i64, st) {\n%%z: i64 = const 0\n%%one: i64 = const 1\n"
                 "%%three: i64 = const 3\n%%eight: i64 = const 8\n%%k19: i64 = const 19\n%%k20: i64 = const 20\n%%k40: i64 = const 40\n%%z8: i8 = const 0\n%%k8: i8 = trunc %%k\n"
                 "%%r: i64, %%y1: i64, $e = loop (%%i: i64 = %%z, %%g: i64 = %s, $l = $s) {\n%s}\n%%y2: i64 = mul %%y1, %%k19\n%%y3: i64 = add %%y2, %%r\nreturn %%y3, $e\n}\n"
                 "func @t(%%n: i64, %%k: i64, $s) -> (i64, st) {\n  %%o: ptr, $a = slot $s size=700 align=16\n  %%z: i64 = const 0\n  %%one: i64 = const 1\n  %%k31: i64 = const 31\n"
                 "  %%len: i64 = const 700\n  %%x: i64 = const %s\n  %%k100: i64 = const 100\n  %%k280: i64 = const 280\n"
                 "  $b = loop (%%fi: i64 = %%z, %%fv: i64 = %%k31, $fl = $a) {\n    %%fat: ptr = ptradd %%o, %%fi\n    %%fv8: i8 = trunc %%fv\n    $fm = store %%fat, %%fv8, $fl align=1\n"
                 "    %%fw: i64 = mul %%fv, %%k31\n    %%fu: i64 = add %%fw, %%fi\n    %%fj: i64 = add %%fi, %%one\n    %%fq: i1 = icmp.uge %%fj, %%len\n    if %%fq {\n      exit 1, $fm\n    } else {\n      yield\n    }\n    next %%fj, %%fu, $fm\n  }\n"
                 "  %%d: ptr = ptradd %%o, %%k100\n  %%pa: ptr = ptradd %%d, %%x\n  %%pb: ptr = ptradd %%o, %%k280\n"
                 "  %%r: i64, $c = call @f(%%d, %%pa, %%pb, %%n, %%k, %%x, $b)\n"
                 "  %%h: i64, $e = loop (%%i: i64 = %%z, %%a: i64 = %%r, $l = $c) {\n    %%q: i1 = icmp.uge %%i, %%len\n    if %%q {\n      exit 1, %%a, $l\n    } else {\n      yield\n    }\n"
                 "    %%at: ptr = ptradd %%o, %%i\n    %%v8: i8, $m = load %%at, $l align=1\n    %%v: i64 = zext %%v8\n    %%a1: i64 = mul %%a, %%k31\n    %%a2: i64 = add %%a1, %%v\n"
                 "    %%j: i64 = add %%i, %%one\n    next %%j, %%a2, $m\n  }\n  return %%h, $e\n}\n",
                 own ? "func @memcpy(%p: ptr, %q: ptr, %n: i64, $s) -> (ptr, st) {\n  return %p, $s\n}\n" : "", t[k].begin ? "%n" : "%k", t[k].body, at[own ? 5 : far]);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: lanes: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"lanes", false, g_pass_lanes, G_PASS_EVERY}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        const uint32_t copies = op_in(&m, "f", G_MEMCPY), loops = op_in(&m, "f", G_LOOP);
        const char way = copies ? 'C' : loops == 2 ? 'L' : '-', want_way = own && t[k].way == 'C' ? 'L' : t[k].way;
        if (way != want_way) fprintf(stderr, "pass_test: lanes: %s: %c, want %c\n", t[k].what, way, want_way);
        CHECK(way == want_way && copies < 2);
        for (uint64_t n = 0; n < 24; n++) {
            const uint64_t rounds = n < 20 ? n : n * 2 - 7, want = ending(&orig, "t", rounds, 0xA5C3), got = ending(&m, "t", rounds, 0xA5C3);
            if (got != want) fprintf(stderr, "pass_test: lanes: %s: %s from d: %llu rounds: %llx, want %llx\n", t[k].what, at[own ? 5 : far], (unsigned long long)rounds, (unsigned long long)got, (unsigned long long)want);
            CHECK(got == want && want != ~0ull);
        }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
#undef TOP
#undef READ
#undef WRITE
#undef GO
}

/* The pass "seek" alone. Each loop goes from %from up to %n over bytes at %p and %q, which end where their slots end, so
 * that a byte read past what is stated stops the run. `way`: S looks 16 at a time, - left alone. */
static void test_seek(void) {
#define TOP "%in: i1 = icmp.ult %i, %n\nif %in {\nyield\n} else {\nexit 1, %n, $l\n}\n"
#define READ(v, row, st) "%p" v ": ptr = ptradd " row ", %i\n%" v ": i8, $" v " = load %p" v ", " st " align=1\n%" v "6: i64 = zext %" v "\n"
#define ASK(c, r, st) "if " c " {\nexit 1, " r ", " st "\n} else {\nyield\n}\n"
#define GO(st) "%j: i64 = add %i, %one\nnext %j, " st "\n"
#define BOTH "readable %p, %n\nreadable %q, %n\n"
    static const struct { const char *what, *said, *body, *c; char way; } t[] = {
        {"a byte", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") GO("$u"), "34", 'S'},
        {"a number given", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %c, %u6\n" ASK("%h", "%i", "$u") GO("$u"), "34", 'S'},
        {"a number that is no byte", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %c\n" ASK("%h", "%i", "$u") GO("$u"), "290", 'S'},
        {"going on where it differs", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.ne %u6, %c\nif %h {\nyield\n} else {\nexit 1, %i, $u\n}\n" GO("$u"), "34", 'S'},
        {"one of two bytes", BOTH, TOP READ("u", "%p", "$l") "%h1: i1 = icmp.eq %u6, %c\n%h2: i1 = icmp.eq %u6, %k77\n%h: i1 = or %h1, %h2\n" ASK("%h", "%i", "$u") GO("$u"), "34", 'S'},
        {"two bytes, one after the other", BOTH, TOP READ("u", "%p", "$l") "%h1: i1 = icmp.eq %u6, %k77\n" ASK("%h1", "%one", "$u") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") GO("$u"), "34", 'S'},
        {"a byte in both rows", BOTH, TOP READ("u", "%p", "$l") READ("v", "%q", "$u") "%h1: i1 = icmp.eq %u6, %k34\n%h2: i1 = icmp.eq %v6, %k34\n%h: i1 = and %h1, %h2\n" ASK("%h", "%i", "$v") GO("$v"), "34", 'S'},
        {"where two rows differ", BOTH, TOP READ("u", "%p", "$l") READ("v", "%q", "$u") "%h: i1 = icmp.ne %u6, %v6\n" ASK("%h", "%i", "$v") GO("$v"), "34", 'S'},
        {"one byte further on", "%w: i1 = icmp.ugt %n, %k64\n$w = trapif %w, $s code=1\nreadable %p, %k65\n", TOP "%i1: i64 = add %i, %one\n%pu: ptr = ptradd %p, %i1\n%u: i8, $u = load %pu, $l align=1\n%h: i1 = icmp.eq %u, %b34\n" ASK("%h", "%i", "$u") GO("$u"), "34", 'S'},
        {"one byte further on than stated", "readable %p, %n\n", TOP "%i1: i64 = add %i, %one\n%pu: ptr = ptradd %p, %i1\n%u: i8, $u = load %pu, $l align=1\n%h: i1 = icmp.eq %u, %b34\n" ASK("%h", "%i", "$u") GO("$u"), "34", '-'},
        {"nothing stated", "", TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") GO("$u"), "34", '-'},
        {"one row stated of two", "readable %p, %n\n", TOP READ("u", "%p", "$l") READ("v", "%q", "$u") "%h: i1 = icmp.ne %u6, %v6\n" ASK("%h", "%i", "$v") GO("$v"), "34", '-'},
        {"fewer bytes stated", "%few: i64 = shr.u %n, %one\nreadable %p, %few\n", TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") GO("$u"), "34", '-'},
        {"stated before a call into C", BOTH "$w = call @c($s)\n", TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") GO("$u"), "34", 'x'},
        {"stated before going to another place", BOTH "$w = swapctx %p, %q, $s\n", TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") GO("$u"), "34", 'x'},
        {"a call into C in the loop", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") "$w1 = call @c($u)\n" GO("$w1"), "34", 'x'},
        {"a run of one byte", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.ne %u6, %one\n" ASK("%h", "%i", "$u") GO("$u"), "34", '-'},
        {"a byte above", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.ugt %u6, %k19\n" ASK("%h", "%i", "$u") GO("$u"), "34", '-'},
        {"every other byte", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") "%j: i64 = add %i, %two\nnext %j, $u\n", "34", '-'},
        {"volatile", BOTH, TOP "%pu: ptr = ptradd %p, %i\n%u: i8, $u = load %pu, $l align=1 volatile\n%h: i1 = icmp.eq %u, %b34\n" ASK("%h", "%i", "$u") GO("$u"), "34", '-'},
        {"what it passes written", BOTH, TOP READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") "$w1 = store %pu, %b34, $u align=1\n" GO("$w1"), "34", '-'},
        {"up to and with n", "readable %p, %n\n", "%in: i1 = icmp.ule %i, %n\nif %in {\nyield\n} else {\nexit 1, %n, $l\n}\n" READ("u", "%p", "$l") "%h: i1 = icmp.eq %u6, %k34\n" ASK("%h", "%i", "$u") GO("$u"), "34", 'x'},
    };
#undef TOP
#undef READ
#undef ASK
#undef GO
#undef BOTH
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        const bool far = strstr(t[k].what, "further on") != nullptr;
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"one\" exit=9\nextern @c(st) -> (st)\n"
                 "func @f(%%p: ptr, %%q: ptr, %%n: i64, %%c: i64, %%from: i64, $s) -> (i64, st) {\n%%one: i64 = const 1\n%%two: i64 = const 2\n%%k19: i64 = const 19\n%%k34: i64 = const 34\n%%k64: i64 = const 64\n"
                 "%%k65: i64 = const 65\n%%k77: i64 = const 77\n%%b34: i8 = const 34\n%s%%r: i64, $e = loop (%%i: i64 = %%from, $l = %s) {\n%s}\nreturn %%r, $e\n}\n"
                 /* n bytes of 1, but for the one at `at` and the one 3 after it, which are 34; the other row is all 1 */
                 "func @t(%%n: i64, %%at: i64, $s) -> (i64, st) {\n%%o: ptr, $a = slot $s size=128 align=16\n%%o2: ptr, $b = slot $a size=128 align=16\n%%z: i64 = const 0\n%%one: i64 = const 1\n%%k3: i64 = const 3\n"
                 "%%b1: i8 = const 1\n%%b34: i8 = const 34\n%%k128: i64 = const 128\n%%c: i64 = const %s\n%%k65: i64 = const 65\n$b1 = memset %%o, %%b1, %%k128, $b\n$b2 = memset %%o2, %%b1, %%k128, $b1\n"
                 "%%room: i64 = sub %%k128, %s\n%%p: ptr = ptradd %%o, %%room\n%%q: ptr = ptradd %%o2, %%room\n%%at3: i64 = add %%at, %%k3\n"
                 "%%in: i1 = icmp.ult %%at, %%n\n$d = if %%in {\n%%x: ptr = ptradd %%p, %%at\n$x = store %%x, %%b34, $b2 align=1\nyield $x\n} else {\nyield $b2\n}\n"
                 "%%in3: i1 = icmp.ult %%at3, %%n\n$g = if %%in3 {\n%%y: ptr = ptradd %%p, %%at3\n$y = store %%y, %%b34, $d align=1\nyield $y\n} else {\nyield $d\n}\n"
                 "%%r0: i64, $h = call @f(%%p, %%q, %%n, %%c, %%z, $g)\n%%from: i64 = shr.u %%n, %%k3\n%%r1: i64, $i = call @f(%%p, %%q, %%n, %%c, %%from, $h)\n"
                 "%%m: i64 = mul %%r0, %%k128\n%%r: i64 = add %%m, %%r1\nreturn %%r, $i\n}\n",
                 t[k].said, strstr(t[k].said, "$w = ") ? "$w" : "$s", t[k].body, t[k].c, far && t[k].way == 'S' ? "%k65" : far ? "%k128" : "%n");
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: seek: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"seek", false, g_pass_seek, G_PASS_ASIDE}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        for (int again = 0; again < 2; again++) CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        const uint32_t loops = op_in(&m, "f", G_LOOP);
        if (loops != (t[k].way == 'S' ? 2u : 1u)) fprintf(stderr, "pass_test: seek: %s: %u loops\n", t[k].what, loops);
        CHECK(loops == (t[k].way == 'S' ? 2u : 1u));
        for (uint64_t n = 0; n <= 50 && t[k].way != 'x'; n += n < 36 ? 1 : 7)
            for (uint64_t at = 0; at <= n; at += at < 18 ? 1 : 5) {
                const uint64_t want = ending(&orig, "t", n, at), got = ending(&m, "t", n, at);
                if (got != want) fprintf(stderr, "pass_test: seek: %s: at %llu of %llu: %llx, want %llx\n", t[k].what, (unsigned long long)at, (unsigned long long)n, (unsigned long long)got, (unsigned long long)want);
                CHECK(got == want && want != ~0ull);
            }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* The pass "words" alone: `bytes` bytes from %p + %at on, compared one by one with numbers where %at + `asked` <= %n.
 * The row ends where its slot ends. `loads`: how many there are after it. */
static void test_words(void) {
    enum { PLAIN, UNSAID, CALLS, MIDDLE, USED, AGAIN, LATER, OTHER_END, LAST_CALL, ROUNDS };
    static const struct { const char *what; unsigned bytes, asked, loads; int how; } t[] = {
        {"two bytes", 2, 2, 1, PLAIN},          {"three", 3, 3, 2, PLAIN},         {"four", 4, 4, 1, PLAIN},
        {"seven", 7, 7, 3, PLAIN},              {"eight", 8, 8, 1, PLAIN},         {"nine", 9, 9, 2, PLAIN},
        {"fifteen", 15, 15, 4, PLAIN},          {"one", 1, 1, 1, PLAIN},           {"four, more of them there", 4, 6, 1, PLAIN},
        {"four, three known to be there", 4, 3, 3, PLAIN},                         {"four, nothing stated", 4, 4, 4, UNSAID},
        {"four, stated before a call into C", 4, 4, 4, CALLS},                     {"four, a store in the middle", 4, 4, 2, MIDDLE},
        {"four, one asked for again", 4, 4, 3, USED},                              {"four, the last leaves elsewhere", 4, 4, 3, OTHER_END},
        {"four, a call into C behind them", 4, 4, 1, LAST_CALL},                   {"four, one widened twice", 4, 4, 3, AGAIN},
        {"four, one used again behind them", 4, 4, 3, LATER},
        {"four, in a loop that calls C", 4, 4, 4, ROUNDS},
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        const bool runs = t[k].how != CALLS && t[k].how != LAST_CALL && t[k].how != ROUNDS;
        char text[8192];
        size_t n = (size_t)snprintf(text, sizeof text,
            "gir 1 ptrbits=64\ntrap 1 \"one\" exit=9\nextern @c(st) -> (st)\nfunc @f(%%p: ptr, %%n: i64, %%at: i64, $s) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%two: i64 = const 2\n%%need: i64 = const %u\n%s"
            "%%end: i64, %%o: i1 = addo.u %%at, %%need\n%%far: i1 = icmp.ugt %%end, %%n\n%%no: i1 = or %%o, %%far\nif %%no {\nreturn %%two, $s\n} else {\nyield\n}\n%s%%q: ptr = ptradd %%p, %%at\n%%r: i64, $e = %s {\n%%r1: i64, $e1 = block {\n",
            t[k].asked, t[k].how == UNSAID ? "" : "readable %p, %n\n", t[k].how == CALLS ? "$s0 = call @c($s)\n" : t[k].how == ROUNDS ? "" : "$s0 = block {\nyield $s\n}\n", t[k].how == ROUNDS ? "loop ($s0 = $s)" : "block");
        for (unsigned b = 0; b < t[k].bytes; b++) {
            const bool put = t[k].how == MIDDLE && b == 2;
            char from[16];
            snprintf(from, sizeof from, put ? "$put" : "$s%u", b);
            n += (size_t)snprintf(text + n, sizeof text - n, "%s%%o%u: i64 = const %u\n%%q%u: ptr = ptradd %%q, %%o%u\n%%b%u: i8, $s%u = load %%q%u, %s align=1\n",
                                  put ? "%pv: i8 = const 200\n$put = store %q, %pv, $s2 align=1\n" : "", b, b, b, b, b, b + 1, b, from);
            if (t[k].how == AGAIN && b == 0) n += (size_t)snprintf(text + n, sizeof text - n, "%%again: i64 = zext %%b0\n");
            const char *const later = t[k].how == LATER && b == 0 ? "%later: i64 = zext %b0\n" : ""; /* after the question */
            n += (size_t)snprintf(text + n, sizeof text - n, "%%w%u: i64 = zext %%b%u\n%%k%u: i64 = const %u\n%%c%u: i1 = icmp.ne %%w%u, %%k%u\n%sif %%c%u {\nexit %u, %s, $s%u\n} else {\nyield\n}\n",
                                  b, b, b, 200 + b, b, b, b, later, b, t[k].how == OTHER_END && b + 1 == t[k].bytes ? 2u : 1u, t[k].how == USED && b == 0 ? "%w0" : t[k].how == AGAIN && b == 0 ? "%again" : "%zero", b + 1);
        }
        char last[16];
        snprintf(last, sizeof last, "$s%u", t[k].bytes);
        if (t[k].how == LAST_CALL) n += (size_t)snprintf(text + n, sizeof text - n, "$end = call @c(%s)\n", last), snprintf(last, sizeof last, "$end");
        n += (size_t)snprintf(text + n, sizeof text - n, "exit 1, %s, %s\n}\n%%r2: i64 = add %%r1, %%two\n%s}\nreturn %%r, $e\n}\n"
            "func @t(%%n: i64, %%bad: i64, $s) -> (i64, st) {\n%%o: ptr, $a = slot $s size=64 align=16\n%%z: i64 = const 0\n%%one: i64 = const 1\n%%two: i64 = const 2\n%%k64: i64 = const 64\n%%k200: i64 = const 200\n%%b7: i8 = const 7\n"
            "%%room: i64 = sub %%k64, %%n\n%%p: ptr = ptradd %%o, %%room\n"
            "$b = loop (%%i: i64 = %%two, $l = $a) {\n%%in: i1 = icmp.ult %%i, %%n\nif %%in {\nyield\n} else {\nexit 1, $l\n}\n%%x: ptr = ptradd %%p, %%i\n%%d: i64 = sub %%i, %%two\n%%v: i64 = add %%k200, %%d\n%%v8: i8 = trunc %%v\n%%h: i1 = icmp.eq %%d, %%bad\n%%y: i8 = select %%h, %%b7, %%v8\n"
            "$m = store %%x, %%y, $l align=1\n%%j: i64 = add %%i, %%one\nnext %%j, $m\n}\n%%r: i64, $e = call @f(%%p, %%n, %%two, $b)\nreturn %%r, $e\n}\n", t[k].how == LATER ? "%later" : "%one", last,
            t[k].how == ROUNDS ? "%go: i1 = icmp.eq %r1, %one\nif %go {\nexit 1, %r2, $e1\n} else {\nyield\n}\n$nx = call @c($e1)\nnext $nx\n" : "yield %r2, $e1\n");
        CHECK(n < sizeof text);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: words: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"words", false, g_pass_words, G_PASS_ASIDE}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        const uint32_t loads = op_in(&m, "f", G_LOAD);
        if (loads != t[k].loads) fprintf(stderr, "pass_test: words: %s: %u loads, want %u\n", t[k].what, loads, t[k].loads);
        CHECK(loads == t[k].loads);
        for (uint64_t len = 0; len <= 20 && runs; len++)
            for (uint64_t bad = 0; bad <= t[k].bytes; bad++) {
                if (t[k].asked < t[k].bytes && len >= 2 + t[k].asked && len < 2 + t[k].bytes) continue; /* reads past the row by itself */
                const uint64_t want = ending(&orig, "t", len, bad), got = ending(&m, "t", len, bad);
                if (got != want) fprintf(stderr, "pass_test: words: %s: %llu bytes, wrong at %llu: %llx, want %llx\n", t[k].what, (unsigned long long)len, (unsigned long long)bad, (unsigned long long)got, (unsigned long long)want);
                CHECK(got == want && want != ~0ull);
            }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* The pass "aegraph" on operations that tell of their overflow: how many are left. */
static void test_overflow(void) {
#define ASK(o) "%q" o ": i64 = zext %" o "\n"
    static const struct { const char *what, *body; unsigned left; } t[] = {
        {"asked for by nobody", "%a: i64, %o: i1 = addo.u %x, %y\n%b: i64, %p: i1 = mulo.s %a, %x\n%c: i64, %g: i1 = subo.u %b, %y\n%d: i64, %h: i1 = addo.s %c, %x\n%e: i64, %i: i1 = subo.s %d, %a\n%r: i64, %j: i1 = mulo.u %e, %b\n", 0},
        {"asked for by a check", "%a: i64, %o: i1 = addo.u %x, %y\n$1 = trapif %o, $s code=1\n%r: i64 = add %a, %x\n", 1},
        {"made twice", "%a: i64, %o: i1 = addo.u %x, %y\n%b: i64, %p: i1 = addo.u %x, %y\n" ASK("o") ASK("p") "%c: i64 = add %a, %b\n%d: i64 = xor %c, %qo\n%r: i64 = add %d, %qp\n", 1},
        {"made twice, the sum of one and the overflow of the other", "%a: i64, %o: i1 = mulo.u %x, %y\n%b: i64, %p: i1 = mulo.u %x, %y\n" ASK("p") "%r: i64 = xor %a, %qp\n", 1},
        {"a sum the other way round", "%a: i64, %o: i1 = addo.s %x, %y\n%b: i64, %p: i1 = addo.s %y, %x\n" ASK("o") ASK("p") "%c: i64 = add %a, %b\n%d: i64 = xor %c, %qo\n%r: i64 = add %d, %qp\n", 1},
        {"a product the other way round", "%a: i64, %o: i1 = mulo.u %x, %y\n%b: i64, %p: i1 = mulo.u %y, %x\n" ASK("o") ASK("p") "%c: i64 = add %a, %b\n%d: i64 = xor %c, %qo\n%r: i64 = add %d, %qp\n", 1},
        {"a difference the other way round", "%a: i64, %o: i1 = subo.u %x, %y\n%b: i64, %p: i1 = subo.u %y, %x\n" ASK("o") ASK("p") "%c: i64 = mul %a, %qp\n%d: i64 = xor %c, %qo\n%r: i64 = add %d, %b\n", 2},
        {"with a sign and without", "%a: i64, %o: i1 = addo.s %x, %y\n%b: i64, %p: i1 = addo.u %x, %y\n" ASK("o") ASK("p") "%c: i64 = shl %qo, %one\n%d: i64 = xor %c, %a\n%r: i64 = add %d, %qp\n", 2},
        {"further in", "%a: i64, %o: i1 = subo.u %x, %y\n" ASK("o") "%w: i64 = if %c0 {\n%b: i64, %p: i1 = subo.u %x, %y\n" ASK("p") "%c: i64 = add %b, %qp\nyield %c\n} else {\nyield %three\n}\n%r: i64 = xor %w, %qo\n", 1},
        {"in a loop, made before it", "%a: i64, %o: i1 = subo.u %x, %y\n" ASK("o") "%w: i64 = loop (%i: i64 = %zero, %g: i64 = %a) {\n%b: i64, %p: i1 = subo.u %x, %y\n" ASK("p") "%c: i64 = add %g, %qp\n%n: i64 = add %i, %one\n%d: i1 = icmp.uge %n, %three\nif %d {\nexit 1, %c\n} else {\nyield\n}\nnext %n, %c\n}\n%r: i64 = xor %w, %qo\n", 1},
        {"on one way only", "%w: i64 = if %c0 {\n%b: i64, %p: i1 = subo.u %x, %y\n" ASK("p") "%c: i64 = add %b, %qp\nyield %c\n} else {\nyield %three\n}\n%a: i64, %o: i1 = subo.u %x, %y\n" ASK("o") "%d: i64 = add %a, %qo\n%r: i64 = xor %w, %d\n", 2},
        {"on both ways of an if", "%w: i64 = if %c0 {\n%b: i64, %p: i1 = subo.u %x, %y\n" ASK("p") "%c: i64 = add %b, %qp\nyield %c\n} else {\n%a: i64, %o: i1 = subo.u %x, %y\n" ASK("o") "%d: i64 = xor %a, %qo\nyield %d\n}\n%r: i64 = add %w, %one\n", 2},
    };
#undef ASK
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"one\" exit=9\nfunc @f(%%x: i64, %%y: i64, $s) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%three: i64 = const 3\n"
                 "%%c0: i1 = icmp.ult %%x, %%three\n%sreturn %%r, %s\n}\n", t[k].body, strstr(t[k].body, "$1") ? "$1" : "$s");
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: overflow: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"aegraph", false, g_pass_aegraph, G_PASS_EVERY}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        unsigned left = 0;
        for (size_t o = 0; o < 6; o++) left += count_op(&m, (const g_op[]){G_ADDO_S, G_ADDO_U, G_SUBO_S, G_SUBO_U, G_MULO_S, G_MULO_U}[o]);
        if (left != t[k].left) fprintf(stderr, "pass_test: overflow: %s: %u left, want %u\n", t[k].what, left, t[k].left);
        CHECK(left == t[k].left);
        static const uint64_t in[] = {0, 1, 2, 3, 5, 1ull << 32, (1ull << 63) - 1, 1ull << 63, ~0ull - 1, ~0ull};
        for (size_t i = 0; i < 100; i++) CHECK(ending(&orig, "f", in[i / 10], in[i % 10]) == ending(&m, "f", in[i / 10], in[i % 10]));
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* The passes "count" and "strength" on a loop from %x down to 0 or up to %y: `made`: whether the pass changes it. */
static void test_loops(void) {
    static const struct { const char *what, *body; bool count, strength; } t[] = {
#define LOOP(in) "%r: i64, $r = loop (%i: i64 = %zero, %a: i64 = %y, $l = $s) {\n%d: i1 = icmp.uge %i, %x\nif %d {\nexit 1, %a, $l\n} else {\nyield\n}\n" in "%n: i64 = add %i, %one\nnext %n, %b, $l\n}\n"
#define COUNT(cmp, sum, given, other) LOOP("%b: i64 = block {\n%c: i1 = icmp." cmp "\nif %c {\n%u: i64 = " sum "\nexit 1, " given "\n} else {\nyield\n}\nyield " other "\n}\n")
        {"counts what is equal", COUNT("eq %i, %three", "add %a, %one", "%u", "%a"), true, false},
        {"counts what differs", COUNT("ne %i, %y", "add %a, %one", "%u", "%a"), true, false},
        {"counts down what is below", COUNT("ult %i, %y", "sub %a, %one", "%u", "%a"), true, false},
        {"counts what is above", COUNT("ugt %i, %three", "add %a, %one", "%u", "%a"), true, false},
        {"a comparison with a sign", COUNT("slt %i, %y", "add %a, %one", "%u", "%a"), false, false},
        {"adds three", COUNT("eq %i, %three", "add %a, %three", "%u", "%a"), false, false},
        {"adds to another value", COUNT("eq %i, %three", "add %i, %one", "%u", "%a"), false, false},
        {"gives another value", COUNT("eq %i, %three", "add %a, %one", "%i", "%a"), false, false},
        {"gives the counted value otherwise", COUNT("eq %i, %three", "add %a, %one", "%a", "%i"), false, false},
        {"two values, one counted", "%r: i64, $r = loop (%i: i64 = %zero, %a: i64 = %y, $l = $s) {\n%d: i1 = icmp.uge %i, %x\nif %d {\nexit 1, %a, $l\n} else {\nyield\n}\n%b: i64, %e: i64 = block {\n%c: i1 = icmp.eq %i, %three\nif %c {\n%u: i64 = add %a, %one\nexit 1, %u, %i\n} else {\nyield\n}\nyield %a, %i\n}\n%n: i64 = add %e, %one\nnext %n, %b, $l\n}\n", true, false},
        {"two values, both changed", "%r: i64, $r = loop (%i: i64 = %zero, %a: i64 = %y, $l = $s) {\n%d: i1 = icmp.uge %i, %x\nif %d {\nexit 1, %a, $l\n} else {\nyield\n}\n%b: i64, %e: i64 = block {\n%c: i1 = icmp.eq %i, %three\nif %c {\n%u: i64 = add %a, %one\nexit 1, %u, %five\n} else {\nyield\n}\nyield %a, %i\n}\n%n: i64 = add %e, %one\nnext %n, %b, $l\n}\n", false, false},
        {"the counted value twice", "%r: i64, $r = loop (%i: i64 = %zero, %a: i64 = %y, $l = $s) {\n%d: i1 = icmp.uge %i, %x\nif %d {\nexit 1, %a, $l\n} else {\nyield\n}\n%b: i64, %e: i64 = block {\n%c: i1 = icmp.eq %i, %three\nif %c {\n%u: i64 = add %a, %one\nexit 1, %u, %u\n} else {\nyield\n}\nyield %a, %a\n}\n%n: i64 = add %i, %one\n%w: i64 = mul %b, %three\n%v: i64 = xor %w, %e\nnext %n, %v, $l\n}\n", false, false},
        {"one of two values made before", LOOP("%u: i64 = add %a, %three\n%b: i64 = block {\n%c: i1 = icmp.ult %i, %y\nif %c {\nexit 1, %u\n} else {\nyield\n}\nyield %a\n}\n"), true, false},
        {"one of two values, by a comparison with a sign", LOOP("%u: i64 = add %a, %three\n%b: i64 = block {\n%c: i1 = icmp.sge %i, %y\nif %c {\nexit 1, %i\n} else {\nyield\n}\nyield %u\n}\n"), true, false},
        {"one of two values, by no comparison", LOOP("%h: i64 = and %i, %one\n%c: i1 = trunc %h\n%b: i64 = block {\nif %c {\nexit 1, %i\n} else {\nyield\n}\nyield %a\n}\n"), false, false},
        {"one of two bits", LOOP("%c: i1 = icmp.ult %i, %y\n%h: i1 = icmp.eq %a, %y\n%w: i1 = block {\nif %c {\nexit 1, %h\n} else {\nyield\n}\nyield %c0\n}\n%b: i64 = zext %w\n"), false, false},
        {"one of two values, two regions out", LOOP("%c: i1 = icmp.ult %i, %three\n%b: i64 = block {\nblock {\nif %c {\nexit 2, %a\n} else {\nyield\n}\nexit 1, %y\n}\nyield %five\n}\n"), true, false},
        {"two values given to two regions", LOOP("%c: i1 = icmp.ult %i, %three\n%b: i64 = block {\n%v: i64 = block {\nif %c {\nexit 2, %a\n} else {\nyield\n}\nyield %y\n}\n%w: i64 = add %v, %three\nyield %w\n}\n"), false, false},
        {"one of two values and another besides", LOOP("%c: i1 = icmp.ult %i, %three\n%v: i64, %w: i64 = block {\nif %c {\nexit 1, %a, %i\n} else {\nyield\n}\nyield %y, %three\n}\n%b: i64 = xor %v, %w\n"), false, false},
        {"no loop", "%r: i64 = block {\nif %c0 {\n%u: i64 = add %x, %one\nexit 1, %u\n} else {\nyield\n}\nyield %x\n}\n%k: i64 = add %r, %one\n%r2: i64, $r = block {\nyield %k, $s\n}\n", false, false},
        {"a product with the counter", LOOP("%m: i64 = mul %y, %i\n%b: i64 = xor %a, %m\n"), false, true},
        {"the counter first", LOOP("%m: i64 = mul %i, %y\n%b: i64 = add %a, %m\n"), false, true},
        {"a product with the counter twice", LOOP("%m: i64 = mul %y, %i\n%q: i64 = mul %i, %y\n%u: i64 = add %q, %m\n%b: i64 = xor %a, %u\n"), false, true},
        {"three products: two carried", LOOP("%m: i64 = mul %y, %i\n%q: i64 = mul %x, %i\n%w: i64 = mul %j, %i\n%u: i64 = add %q, %m\n%v: i64 = xor %u, %w\n%b: i64 = add %a, %v\n"), false, true},
        {"a product with a constant", LOOP("%m: i64 = mul %three, %i\n%b: i64 = xor %a, %m\n"), false, false},
        {"a product with what the loop changes", LOOP("%m: i64 = mul %a, %i\n%b: i64 = add %y, %m\n"), false, false},
        {"a product of the counter with itself", LOOP("%m: i64 = mul %i, %i\n%b: i64 = add %a, %m\n"), false, false},
        {"a product further in", LOOP("%b: i64 = if %c0 {\n%m: i64 = mul %y, %i\n%u: i64 = add %a, %m\nyield %u\n} else {\nyield %a\n}\n"), false, true},
        {"steps of three down", "%r: i64, $r = loop (%i: i64 = %x, %a: i64 = %y, $l = $s) {\n%d: i1 = icmp.ule %i, %three\nif %d {\nexit 1, %a, $l\n} else {\nyield\n}\n%m: i64 = mul %y, %i\n%b: i64 = xor %a, %m\n%n: i64 = sub %i, %three\nnext %n, %b, $l\n}\n", false, true},
        {"a counter that doubles", "%r: i64, $r = loop (%i: i64 = %one, %a: i64 = %y, $l = $s) {\n%d: i1 = icmp.uge %i, %x\nif %d {\nexit 1, %a, $l\n} else {\nyield\n}\n%m: i64 = mul %y, %i\n%b: i64 = xor %a, %m\n%n: i64 = add %i, %i\nnext %n, %b, $l\n}\n", false, false},
        {"a loop around another", "%r: i64, $r = loop (%i: i64 = %zero, %a: i64 = %y, $l = $s) {\n%d: i1 = icmp.uge %i, %x\nif %d {\nexit 1, %a, $l\n} else {\nyield\n}\n%m: i64 = mul %y, %i\n%b: i64, $k = loop (%g: i64 = %zero, $q = $l) {\n%w: i1 = icmp.uge %g, %three\nif %w {\nexit 1, %m, $q\n} else {\nyield\n}\n%f: i64 = add %g, %one\nnext %f, $q\n}\n%n: i64 = add %i, %one\nnext %n, %b, $k\n}\n", false, false},
#undef COUNT
#undef LOOP
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\nfunc @f(%%x: i64, %%y: i64, $s) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%three: i64 = const 3\n%%five: i64 = const 5\n"
                 "%%c0: i1 = icmp.ult %%x, %%y\n%%j: i64 = add %%x, %%y\n%sreturn %%r, $r\n}\n", t[k].body);
        const g_pass pass[2] = {{"count", false, g_pass_count, G_PASS_SETTLED}, {"strength", false, g_pass_strength, G_PASS_SETTLED}};
        for (unsigned w = 0; w < 2; w++) {
            const bool want = w ? t[k].strength : t[k].count;
            g_mod orig, m;
            const bool ok = load_text(&orig, text) && load_text(&m, text);
            CHECK(ok);
            if (!ok) { fprintf(stderr, "pass_test: loops: %s\n", t[k].what); break; }
            g_pass_opts opts = {.opt_level = 1, .verify_each = true};
            g_pass_stats st;
            CHECK(g_pass_run_list(&m, &pass[w], 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
            if ((st.changed_runs > 0) != want) fprintf(stderr, "pass_test: %s: %s: %s\n", pass[w].name, t[k].what, want ? "left" : "changed");
            CHECK((st.changed_runs > 0) == want);
            for (uint64_t x = 0; x < 12; x++)
                for (uint64_t y = 0; y < 12; y++) {
                    const uint64_t v = y < 11 ? y : ~0ull - 1, a = run1(&orig, "f", x, v);
                    CHECK(run1(&m, "f", x, v) == a);
                }
            g_mod_free(&orig);
            g_mod_free(&m);
        }
    }
}

/* The pass "walk" on a loop over 512 bytes about %p, %x rounds from %row = %y - 5: `want`: how many pointers walk. */
static void test_walk(void) {
    static const struct { const char *what, *body; uint32_t want; } t[] = {
#define LOOP2(from, step, in) "%r: i64, $r = loop (%i: i64 = " from ", %a: i64 = %y, $l = $s) {\n%d: i1 = icmp.uge %i, %x\nif %d {\nexit 1, %a, $l\n} else {\nyield\n}\n" in "%n: i64 = " step "\nnext %n, %b, $k\n}\n"
#define LOOP(in) LOOP2("%zero", "add %i, %one", in)
#define AT(q, sum, by) "%t" q ": i64 = " sum "\n%u" q ": i64 = shl %t" q ", " by "\n%q" q ": ptr = ptradd %p, %u" q "\n"
#define TAKE "%v: i64, $k = load %q1, $l align=1\n%m: i64 = mul %a, %five\n%b: i64 = xor %m, %v\n"
        {"a row", LOOP(AT("1", "add %row, %i", "%three") TAKE), 1},
        {"the counter first", LOOP(AT("1", "add %i, %row", "%three") TAKE), 1},
        {"words of four bytes", LOOP(AT("1", "add %row, %i", "%two") TAKE), 1},
        {"from two on", LOOP2("%two", "add %i, %one", AT("1", "add %row, %i", "%three") TAKE), 1},
        {"by three", LOOP2("%zero", "add %i, %three", AT("1", "add %row, %i", "%three") TAKE), 1},
        {"by what is known before", LOOP2("%zero", "add %by, %i", AT("1", "add %row, %i", "%two") TAKE), 1},
        {"back", LOOP2("%two", "add %i, %back", AT("1", "add %row, %i", "%three") TAKE), 1},
        {"by what the loop makes", LOOP2("%one", "add %i, %i", AT("1", "add %row, %i", "%three") TAKE), 0},
        {"no sum", LOOP("%u1: i64 = shl %i, %three\n%q1: ptr = ptradd %p, %u1\n" TAKE), 0},
        {"a sum with a constant", LOOP(AT("1", "add %five, %i", "%three") TAKE), 0},
        {"a row the loop changes", LOOP("%w: i64 = and %a, %three\n" AT("1", "add %w, %i", "%three") TAKE), 0},
        {"bytes", LOOP("%t1: i64 = add %row, %i\n%q1: ptr = ptradd %p, %t1\n" TAKE), 0},
        {"a sum asked for besides", LOOP(AT("1", "add %row, %i", "%three") "%v: i64, $k = load %q1, $l align=1\n%b: i64 = xor %t1, %v\n"), 0},
        {"a place asked for besides", LOOP(AT("1", "add %row, %i", "%three") "%v: i64, $k = load %q1, $l align=1\n%b: i64 = xor %u1, %v\n"), 0},
        {"not in every round", LOOP("%b: i64, $k = if %c0 {\n" AT("1", "add %row, %i", "%three") "%v: i64, $h = load %q1, $l align=1\nyield %v, $h\n} else {\nyield %a, $l\n}\n"), 0},
        {"gone past now and then", LOOP("%b: i64, $k = block {\n%c: i1 = icmp.eq %i, %three\nif %c {\nexit 1, %a, $l\n} else {\nyield\n}\n" AT("1", "add %row, %i", "%three") "%v: i64, $h = load %q1, $l align=1\nyield %v, $h\n}\n"), 0},
        {"in a block every round passes", LOOP("%b: i64, $k = block {\n" AT("1", "add %row, %i", "%three") "%v: i64, $h = load %q1, $l align=1\nyield %v, $h\n}\n"), 1},
        {"a load and a store", LOOP(AT("1", "add %row, %i", "%three") AT("2", "add %y, %i", "%three") "%v: i64, $h = load %q1, $l align=1\n%b: i64 = xor %a, %v\n$k = store %q2, %b, $h align=1\n"), 2},
        {"six: five walk, for the loop then carries seven values", LOOP(AT("1", "add %row, %i", "%three") AT("2", "add %y, %i", "%three") AT("3", "add %x, %i", "%three") AT("4", "add %row, %i", "%two") AT("5", "add %y, %i", "%two") AT("6", "add %x, %i", "%two")
            "%v: i64, $1 = load %q1, $l align=1\n%w: i64, $2 = load %q2, $1 align=1\n%e: i64, $3 = load %q3, $2 align=1\n%f: i64, $4 = load %q4, $3 align=1\n%g: i64, $5 = load %q5, $4 align=1\n%g6: i64, $k = load %q6, $5 align=1\n"
            "%h1: i64 = mul %v, %w\n%h2: i64 = xor %e, %f\n%h3: i64 = mul %h2, %g\n%h4: i64 = add %h1, %h3\n%h5: i64 = mul %h4, %g6\n%b: i64 = xor %a, %h5\n"), 5},
        {"a loop around another", LOOP(AT("1", "add %row, %i", "%three") "%v: i64, $h = load %q1, $l align=1\n%b: i64, $k = loop (%g: i64 = %zero, $o = $h) {\n%w: i1 = icmp.uge %g, %three\nif %w {\nexit 1, %v, $o\n} else {\nyield\n}\n%f: i64 = add %g, %one\nnext %f, $o\n}\n"), 0},
#undef TAKE
#undef AT
#undef LOOP
#undef LOOP2
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[8192];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\nfunc @f(%%x: i64, %%y: i64, $s0) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%two: i64 = const 2\n%%three: i64 = const 3\n%%five: i64 = const 5\n"
                 "%%back: i64 = const -1\n%%mid: i64 = const 176\n%%len: i64 = const 512\n%%k31: i64 = const 31\n%%row: i64 = sub %%y, %%five\n%%by: i64 = add %%y, %%one\n%%c0: i1 = icmp.ult %%x, %%y\n"
                 "%%o: ptr, $a = slot $s0 size=512 align=8\n$s = loop (%%z: i64 = %%zero, $f = $a) {\n%%e0: i1 = icmp.uge %%z, %%len\nif %%e0 {\nexit 1, $f\n} else {\nyield\n}\n"
                 "%%z1: ptr = ptradd %%o, %%z\n%%z2: i64 = mul %%z, %%k31\n%%z3: i8 = trunc %%z2\n$z4 = store %%z1, %%z3, $f align=1\n%%z5: i64 = add %%z, %%one\nnext %%z5, $z4\n}\n"
                 "%%p: ptr = ptradd %%o, %%mid\n%sreturn %%r, $r\n}\n", t[k].body);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: walk: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"walk", false, g_pass_walk, G_PASS_ASIDE}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        uint32_t walking = 0;
        for (uint32_t n = 0; n < m.nodes.len; n++) {
            const g_nodeinfo *ni = g_mod_node(&m, (g_node){n});
            for (uint32_t j = 0; ni->op == G_NEXT && j < ni->nargs; j++) walking += g_mod_val(&m, (g_val){g_mod_arg(&m, ni, j)})->ty == G_TY_PTR;
        }
        if (walking != t[k].want) fprintf(stderr, "pass_test: walk: %s: %u pointers, want %u\n", t[k].what, walking, t[k].want);
        CHECK(walking == t[k].want);
        for (uint64_t x = 0; x < 12; x++)
            for (uint64_t y = 0; y < 12; y++) {
                const uint64_t want = run1(&orig, "f", x, y), got = run1(&m, "f", x, y);
                if (got != want) fprintf(stderr, "pass_test: walk: %s: x %llu y %llu\n", t[k].what, (unsigned long long)x, (unsigned long long)y);
                CHECK(got == want && want != ~0ull);
            }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* The pass "literal" on a loop over the bytes of @w (3, 5, 7, 250), %a and %b given: the loops and the loads left in @f. */
static void test_literal(void) {
    static const struct { const char *what, *decls, *body; uint32_t loops, loads; } t[] = {
#define LOOP3(n, in, next) "%r: i64, $r = loop (%i: i64 = %zero, %x: i64 = %a, $l = $s) {\n%d: i1 = icmp.uge %i, " n "\nif %d {\nexit 1, %x, $l\n} else {\nyield\n}\n" in "%j: i64 = add %i, %one\nnext %j, %y, " next "\n}\n"
#define READ "%q: ptr = ptradd %w, %i\n%v: i8, $m = load %q, $l align=1\n%u: i64 = zext %v\n%h: i64 = mul %x, %five\n%y: i64 = add %h, %u\n"
#define PLAIN LOOP3("%four", READ, "$m")
        /* the last round is a copy too, up to where it ends: the load behind that, past the bytes, is never reached */
        {"a loop over all of it", "", PLAIN, 0, 1},
        {"no round at all", "", LOOP3("%zero", READ, "$m"), 1, 1},
        {"one round", "", LOOP3("%one", READ, "$m"), 0, 0},
        {"left before the end", "", LOOP3("%four", READ "%c: i1 = icmp.eq %u, %b\nif %c {\nexit 1, %i, $m\n} else {\nyield\n}\n", "$m"), 0, 1},
        {"a round more than there are bytes", "", LOOP3("%five", "%i3: i64 = and %i, %three\n%q: ptr = ptradd %w, %i3\n%v: i8, $m = load %q, $l align=1\n%u: i64 = zext %v\n%y: i64 = add %x, %u\n", "$m"), 1, 1},
        {"rounds the input decides", "", LOOP3("%b4", READ, "$m"), 1, 1},
        {"no byte read", "", LOOP3("%four", "%y: i64 = mul %x, %five\n", "$l"), 1, 0},
        {"more than sixteen rounds", "", LOOP3("%n17", "%e: i1 = icmp.ult %i, %four\n%y: i64, $m = if %e {\n%q: ptr = ptradd %w, %i\n%v: i8, $g = load %q, $l align=1\n%u: i64 = zext %v\nyield %u, $g\n} else {\nyield %x, $l\n}\n", "$m"), 1, 1},
        {"one load at a known place", "", "%q: ptr = ptradd %w, %one\n%v: i16, $m = load %q, $s align=1\n%u: i64 = zext %v\n%k: i64 = add %a, %u\n%r: i64, $r = block {\nyield %k, $m\n}\n", 0, 0},
        {"a load past the end is left", "", "%q: ptr = ptradd %w, %three\n%c: i1 = icmp.ult %a, %zero\n%r: i64, $r = if %c {\n%v: i16, $m = load %q, $s align=1\n%u: i64 = zext %v\nyield %u, $m\n} else {\nyield %a, $s\n}\n", 0, 1},
        {"volatile", "", LOOP3("%four", "%q: ptr = ptradd %w, %i\n%v: i8, $m = load %q, $l align=1 volatile\n%u: i64 = zext %v\n%y: i64 = add %x, %u\n", "$m"), 1, 1},
        {"another function reads it", "func @g(%p: ptr, $s) -> (i8, st) {\n%v: i8, $m = load %p, $s align=1\nreturn %v, $m\n}\nfunc @h($s) -> (i8, st) {\n%w: ptr = symaddr @w\n%v: i8, $m = call @g(%w, $s)\nreturn %v, $m\n}\n", PLAIN, 0, 1},
        {"another function writes it", "func @g(%v: i8, $s) -> (st) {\n%w: ptr = symaddr @w\n$m = store %w, %v, $s align=1\nreturn $m\n}\n", PLAIN, 1, 1},
        {"a function it is given to writes it", "func @g(%p: ptr, %v: i8, $s) -> (st) {\n$m = store %p, %v, $s align=1\nreturn $m\n}\nfunc @h(%v: i8, $s) -> (st) {\n%w: ptr = symaddr @w\n$m = call @g(%w, %v, $s)\nreturn $m\n}\n", PLAIN, 1, 1},
        {"written through a pointer that walks", "func @g(%n: i64, $s) -> (st) {\n%w: ptr = symaddr @w\n%o: i64 = const 1\n%v: i8 = const 9\n$r = loop (%p: ptr = %w, %i: i64 = %n, $l = $s) {\n%c: i1 = icmp.eq %i, %o\nif %c {\nexit 1, $l\n} else {\nyield\n}\n$m = store %p, %v, $l align=1\n%q: ptr = ptradd %p, %o\n%j: i64 = sub %i, %o\nnext %q, %j, $m\n}\nreturn $r\n}\n", PLAIN, 1, 1},
        {"written behind a sum", "func @g(%v: i8, $s) -> (st) {\n%w: ptr = symaddr @w\n%o: i64 = const 1\n%p: ptr = ptradd %w, %o\n$m = store %p, %v, $s align=1\nreturn $m\n}\n", PLAIN, 1, 1},
        {"its address is kept somewhere", "func @g(%p: ptr, $s) -> (st) {\n%w: ptr = symaddr @w\n$m = store %p, %w, $s align=8\nreturn $m\n}\n", PLAIN, 1, 1},
        {"its address is given back", "func @g($s) -> (ptr, st) {\n%w: ptr = symaddr @w\nreturn %w, $s\n}\n", PLAIN, 1, 1},
        {"a C function is given it", "extern @puts(ptr, st) -> (i32, st)\nfunc @g($s) -> (st) {\n%w: ptr = symaddr @w\n%v: i32, $m = call @puts(%w, $s)\nreturn $m\n}\n", PLAIN, 1, 1},
#undef PLAIN
#undef READ
#undef LOOP3
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ndata @w x\"030507fa\" align=1\n%sfunc @f(%%a: i64, %%b: i64, $s) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%three: i64 = const 3\n%%four: i64 = const 4\n"
                 "%%five: i64 = const 5\n%%n17: i64 = const 17\n%%b4: i64 = and %%b, %%three\n%%w: ptr = symaddr @w\n%sreturn %%r, $r\n}\n", t[k].decls, t[k].body);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: literal: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"literal", false, g_pass_literal, G_PASS_EVERY}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit);
        const uint32_t loops = op_in(&m, "f", G_LOOP), loads = op_in(&m, "f", G_LOAD);
        if (loops != t[k].loops || loads != t[k].loads) fprintf(stderr, "pass_test: literal: %s: %u loops, %u loads\n", t[k].what, loops, loads);
        CHECK(loops == t[k].loops && loads == t[k].loads);
        for (uint64_t a = 0; a < 6; a++)
            for (uint64_t b = 0; b < 9; b++) {
                const uint64_t want = run1(&orig, "f", a, b), got = run1(&m, "f", a, b);
                if (got != want) fprintf(stderr, "pass_test: literal: %s: a %llu b %llu\n", t[k].what, (unsigned long long)a, (unsigned long long)b);
                CHECK(got == want && want != ~0ull);
            }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

/* What a function asks first, asked where it calls itself: how many calls are asked, and the same answers. */
static void test_ask(void) {
#define TWICE "%m: i64 = sub %a, %one\n%x: i64, $x = call @f(%m, %b, $q)\n%n: i64 = sub %a, %two\n%y: i64, $y = call @f(%n, %x, $x)\n%r: i64 = add %x, %y\nreturn %r, $y\n"
#define SMALL(way) "%c: i1 = icmp.ult %a, %two\nif %c {\n" way "} else {\nyield\n}\n"
#define PLAIN SMALL("%w: i64 = add %a, %b\nreturn %w, $q\n")
#define ADD3(x, y, z) "%" x ": i64 = add %a, %b\n%" y ": i64 = mul %" x ", %b\n%" z ": i64 = xor %" y ", %a\n"
    static const struct { const char *what, *body; uint32_t asked; } t[] = {
        {"a question and two calls", "$q = trapif %no, $s code=1\n" PLAIN TWICE, 2},
        {"one call", "$q = trapif %no, $s code=1\n" PLAIN "%m: i64 = sub %a, %one\n%x: i64, $x = call @f(%m, %b, $q)\nreturn %x, $x\n", 0},
        {"the other answer ends it", "$q = trapif %no, $s code=1\n%c: i1 = icmp.uge %a, %two\nif %c {\nyield\n} else {\nreturn %b, $q\n}\n" TWICE, 2},
        {"the way out gives the if its values", "$q = trapif %no, $s code=1\n%c: i1 = icmp.ult %a, %two\n%g: i64, %h: i64, $g = if %c {\n%w: i64 = add %a, %b\nyield %a, %w, $q\n} else {\n"
         "%m: i64 = sub %a, %one\n%x: i64, $x = call @f(%m, %b, $q)\n%n: i64 = sub %a, %two\n%y: i64, $y = call @f(%n, %x, $x)\nyield %x, %y, $y\n}\nreturn %h, $g\n", 2},
        {"more is done with those values", "$q = trapif %no, $s code=1\n%c: i1 = icmp.ult %a, %two\n%g: i64, $g = if %c {\nyield %a, $q\n} else {\n"
         "%m: i64 = sub %a, %one\n%x: i64, $x = call @f(%m, %b, $q)\n%n: i64 = sub %a, %two\n%y: i64, $y = call @f(%n, %x, $x)\nyield %y, $y\n}\n%h: i64 = add %g, %b\nreturn %h, $g\n", 0},
        {"it reads first", "%u: i64, $q = load %k, $s align=8\n%c: i1 = icmp.ult %a, %u\nif %c {\nreturn %u, $q\n} else {\nyield\n}\n" TWICE, 2},
        {"a volatile load first", "%u: i64, $q = load %k, $s align=8 volatile\n%c: i1 = icmp.ult %a, %u\nif %c {\nreturn %u, $q\n} else {\nyield\n}\n" TWICE, 0},
        {"it writes first", "%u: i64, $u = load %k, $s align=8\n%v: i64 = add %u, %one\n$q = store %k, %v, $u align=8\n%c: i1 = icmp.ult %a, %two\nif %c {\nreturn %v, $q\n} else {\nyield\n}\n" TWICE, 0},
        {"it writes on the way out", "$q = trapif %no, $s code=1\n" SMALL("%u: i64, $u = load %k, $q align=8\n%v: i64 = add %u, %one\n$v = store %k, %v, $u align=8\nreturn %v, $v\n") TWICE, 0},
        {"eight operations before", "$q = trapif %no, $s code=1\n" ADD3("e1", "e2", "e3") "%e4: i64 = add %e3, %one\n%e5: i64 = xor %e4, %e2\n" "%c: i1 = icmp.ult %a, %two\nif %c {\nreturn %e3, $q\n} else {\nyield\n}\n" TWICE, 2},
        {"nine", "$q = trapif %no, $s code=1\n" ADD3("e1", "e2", "e3") ADD3("e4", "e5", "e6") "%c: i1 = icmp.ult %a, %two\nif %c {\nreturn %e6, $q\n} else {\nyield\n}\n" TWICE, 0},
        {"four on the way out", "$q = trapif %no, $s code=1\n" SMALL(ADD3("e1", "e2", "e3") "%e4: i64 = add %e3, %one\nreturn %e4, $q\n") TWICE, 2},
        {"five", "$q = trapif %no, $s code=1\n" SMALL(ADD3("e1", "e2", "e3") "%e4: i64 = add %e3, %one\n%e5: i64 = add %e4, %e1\nreturn %e5, $q\n") TWICE, 0},
        {"calls asked already, in an arm and after an if", "$q = trapif %no, $s code=1\n" PLAIN "%m: i64 = sub %a, %one\n%n: i64 = sub %a, %two\n%d: i1 = icmp.eq %m, %two\n%x: i64, $x = if %d {\nyield %b, $q\n} else {\n%x1: i64, $x1 = call @f(%m, %b, $q)\nyield %x1, $x1\n}\n"
         "%y: i64, $y = call @f(%n, %x, $x)\n%r: i64 = add %x, %y\n%z: i64, $z = call @f(%zero, %r, $y)\nreturn %z, $z\n", 1},
        {"a loop comes first", "$q = loop (%i: i64 = %zero, $l = $s) {\n%e: i1 = icmp.eq %i, %two\nif %e {\nexit 1, $l\n} else {\nyield\n}\n%j: i64 = add %i, %one\nnext %j, $l\n}\n" PLAIN TWICE, 0},
#undef ADD3
#undef PLAIN
#undef SMALL
#undef TWICE
    };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        char text[4096];
        snprintf(text, sizeof text,
                 "gir 1 ptrbits=64\ntrap 1 \"no\" exit=1\ndata @k x\"0200000000000000\" align=8\nfunc @f(%%a: i64, %%b: i64, $s) -> (i64, st) {\n%%zero: i64 = const 0\n%%one: i64 = const 1\n%%two: i64 = const 2\n"
                 "%%lots: i64 = const 999\n%%no: i1 = icmp.eq %%a, %%lots\n%%k: ptr = symaddr @k\n%s}\n", t[k].body);
        g_mod orig, m;
        const bool ok = load_text(&orig, text) && load_text(&m, text);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "pass_test: ask: %s\n", t[k].what); continue; }
        const g_pass list[] = {{"ask", false, g_pass_ask, G_PASS_EVERY}};
        g_pass_opts opts = {.opt_level = 1, .verify_each = true};
        g_pass_stats st;
        const uint32_t ifs = op_in(&m, "f", G_IF), calls = op_in(&m, "f", G_CALL);
        /* asked once: the second round finds nothing to do */
        CHECK(g_pass_run_list(&m, list, 1, &opts, nullptr, &st) == G_OK && !st.hit_limit && st.changed_runs == (t[k].asked > 0));
        const uint32_t asked = op_in(&m, "f", G_IF) - ifs;
        if (asked != t[k].asked) fprintf(stderr, "pass_test: ask: %s: %u asked\n", t[k].what, asked);
        CHECK(asked == t[k].asked && op_in(&m, "f", G_CALL) == calls);
        for (uint64_t a = 0; a < 8; a++)
            for (uint64_t b = 0; b < 4; b++) {
                const uint64_t want = run1(&orig, "f", a, b), got = run1(&m, "f", a, b);
                if (got != want) fprintf(stderr, "pass_test: ask: %s: a %llu b %llu\n", t[k].what, (unsigned long long)a, (unsigned long long)b);
                CHECK(got == want && want != ~0ull);
            }
        g_mod_free(&orig);
        g_mod_free(&m);
    }
}

int main(int argc, char **argv) {
    test_pipeline_basics();
    test_shapes_and_invariance();
    test_inline();
    test_short_depth();
    test_skip();
    test_merge();
    test_loads();
    test_fill();
    test_lanes();
    test_seek();
    test_words();
    test_inline_once();
    test_inline_self();
    test_late();
    test_loops();
    test_walk();
    test_literal();
    test_ask();
    test_overflow();
    test_checks();
    test_order();
    test_ring_apart();
    test_after();
    test_sets();
    test_sets_all();
    test_fact_ranges();
    test_div_const();
    test_same(argc > 1 ? argv[1] : nullptr);
    test_place_in_module();
    test_fuzz_and_golden(argc > 1 ? argv[1] : nullptr);
    printf("pass_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
