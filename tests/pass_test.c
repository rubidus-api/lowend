/* pass_test.c - unit, differential, idempotence, phase-order, and shape tests for g_pass. */
#include "g_pass.h"
#include "g_run.h"
#include "g_gen.h"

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
        const g_pass rev[] = {{"divc", false, g_pass_div, false}, {"checks", true, g_pass_checks, false}, {"loads", false, g_pass_loads, false}, {"mem", false, g_pass_mem, false}, {"aegraph", false, g_pass_aegraph, false}, {"merge", false, g_pass_merge, false}, {"inline", false, g_pass_inline, G_PASS_SETTLED}, {"skip", false, g_pass_skip, G_PASS_SETTLED}, {"fill", false, g_pass_fill, G_PASS_SETTLED}, {"short", false, g_pass_short, G_PASS_LAST}, {"late", false, g_pass_late, G_PASS_LAST}, {"facts", false, g_pass_facts, G_PASS_LAST}};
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
            const g_pass rev[] = {{"divc", false, g_pass_div, false}, {"checks", true, g_pass_checks, false}, {"loads", false, g_pass_loads, false}, {"mem", false, g_pass_mem, false}, {"aegraph", false, g_pass_aegraph, false}, {"merge", false, g_pass_merge, false}, {"inline", false, g_pass_inline, G_PASS_SETTLED}, {"skip", false, g_pass_skip, G_PASS_SETTLED}, {"fill", false, g_pass_fill, G_PASS_SETTLED}, {"short", false, g_pass_short, G_PASS_LAST}, {"late", false, g_pass_late, G_PASS_LAST}, {"facts", false, g_pass_facts, G_PASS_LAST}};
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
        for (uint32_t i = 0; i < m.drops.len && i < 7; i++) why[i] = "CPEFD"[((const g_dropinfo *)g_vec_at(&m.drops, i))->why];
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
    snprintf(text, sizeof text, "gir 1 ptrbits=64\nfunc @f(%%a: i64, %%b: i64, $s) -> (i64, st) {\n  %%z: i64 = const 0\n  %%o: i64 = const 1\n%s}\n", body);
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

int main(int argc, char **argv) {
    test_pipeline_basics();
    test_shapes_and_invariance();
    test_inline();
    test_short_depth();
    test_skip();
    test_merge();
    test_loads();
    test_fill();
    test_inline_once();
    test_late();
    test_checks();
    test_fact_ranges();
    test_div_const();
    test_fuzz_and_golden(argc > 1 ? argv[1] : nullptr);
    printf("pass_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
