/* g_gen.c - random G-IR modules (see g_gen.h).
 *
 * The generator walks a function top-down with the builder. It keeps the values it may use
 * where it stands (a pool, cut back when a region ends, since inner values are not visible
 * outside), the slots it may address (with their sizes), and the one state token now live;
 * every operation on state takes that token and leaves its new one, so each token is used
 * once on every path. A region's arms start from the same token and yield their own.
 *
 * Every call that draws a random number or adds a node is a statement of its own, never one
 * of several arguments or initialisers of one expression: C leaves their order open, and
 * the same seed must give the same module from every compiler.
 *
 * Termination: a loop's body opens with `if i >= N { exit 1 ... }` for a constant N, and
 * calls go only to functions made earlier. Each node is charged the product of the trip
 * counts around it, a call the callee's charge times that; a call or loop that would pass
 * G_GEN_MAX_COST is not made.
 */
#include "g_gen.h"

#include <stdio.h>
#include <string.h>

enum { POOL_MAX = 1024, SLOT_MAX = 64, FUNC_MAX = 32, PARAM_MAX = 10, PARAM_DEFAULT = 4, RES_MAX = 10, RES_DEFAULT = 3, RES_REGION = 2 };

typedef struct {
    g_sym sym;
    g_ty params[PARAM_MAX + 1], results[RES_MAX + 1];
    uint32_t np, nr;  /* without the state token */
    uint64_t cost;
} func;

typedef struct {
    g_val p;
    uint64_t size;
    uint8_t cls; /* the memory class of its accesses, 0 for none */
} place;

typedef struct {
    g_mod *m;
    g_b b;
    uint64_t rng;
    g_err err;
    unsigned max_stmts, max_depth, depth, max_params, max_results;
    bool swaps;
    bool ints_only; /* integers up to 64 bits, no floats, no atomics */
    bool no_wide;   /* no i128 (floats and atomics stay) */
    bool lanes, last, head; /* lanes among the numbers; the module's last function,
                     * which a program can start with; its types being drawn: no lanes */
    g_ty pint;
    g_gen_stats *stats;

    g_val pool[POOL_MAX];
    g_ty pty[POOL_MAX];
    uint32_t npool;
    place slots[SLOT_MAX];
    uint32_t nslots;
    g_val st;

    func funcs[FUNC_MAX];
    uint32_t nfuncs, self; /* self: the function being built */
    g_trap traps[3];
    uint32_t ntraps;
    g_sym data;
    bool has_data;
    uint64_t mult, cost;
} gen;

static uint64_t rnd(gen *g) {
    uint64_t z = (g->rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static uint32_t below(gen *g, uint32_t n) { return n ? (uint32_t)(rnd(g) % n) : 0; }
static bool chance(gen *g, uint32_t pct) { return below(g, 100) < pct; }

#define TRY(e)                                                                                 \
    do {                                                                                       \
        g_err e_ = (e);                                                                        \
        if (e_ != G_OK) {                                                                      \
            if (g->err == G_OK) g->err = e_;                                                   \
            return;                                                                            \
        }                                                                                      \
    } while (0)

static void count(gen *g, g_op op, bool nt) {
    if (g->stats) {
        g->stats->ops[op]++;
        if (nt) g->stats->nt++;
    }
    g->cost += g->mult;
}

/* A terminator: counted in the stats, free in the cost (it runs no work of its own). */
static void seen(gen *g, g_op op) {
    if (g->stats) g->stats->ops[op]++;
}

/* ---- values ----------------------------------------------------------------------------- */

static const g_ty INTS[] = {G_TY_I1, G_TY_I8, G_TY_I16, G_TY_I32, G_TY_I64, G_TY_I128};
static const g_ty NUMS[] = {G_TY_I1, G_TY_I8, G_TY_I16, G_TY_I32, G_TY_I64, G_TY_I128, G_TY_F32, G_TY_F64};
#define COUNT(a) (uint32_t)(sizeof(a) / sizeof((a)[0]))

static unsigned bits(gen *g, g_ty t) { return g_ty_bits(t, g->m->ptr_bits); }

static void add(gen *g, g_val v, g_ty t) {
    if (g->npool == POOL_MAX) return;
    g->pool[g->npool] = v;
    g->pty[g->npool++] = t;
}

static uint64_t const_bits(gen *g) {
    static const uint64_t edge[] = {0, 1, 2, 3, 7, 8, 31, 32, 63, 64, 127, 128, 255, 0x7fffffff, 0x80000000,
                                    0xffffffff, 0x7fffffffffffffff, 0x8000000000000000, ~0ull};
    return chance(g, 60) ? edge[below(g, COUNT(edge))] : rnd(g);
}

static g_val make_const(gen *g, g_ty t) {
    g_val v = {G_NONE};
    g_err e;
    if (g_ty_is_lane(t)) { /* the bits of an i128: edges in half of them, a byte over and over in some */
        uint64_t lo = const_bits(g), hi = const_bits(g);
        if (chance(g, 30)) lo = hi = (lo & 0xff) * 0x0101010101010101ull;
        g_val c = {G_NONE};
        e = g_b_iconst(&g->b, G_TY_I128, lo, hi, &c);
        if (e == G_OK) e = g_b_conv(&g->b, G_BITCAST, c, t, &v);
        if (e != G_OK && g->err == G_OK) g->err = e;
        count(g, G_CONST, false);
        count(g, G_BITCAST, false);
        return v;
    }
    if (g_ty_is_float(t)) {
        static const uint64_t f64s[] = {0, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000,
                                        0x4000000000000000, 0x3fe0000000000000, 0x7ff0000000000000,
                                        0x7ff8000000000000, 0x0000000000000001, 0x7fefffffffffffff,
                                        0x41e0000000000000, 0x43e0000000000000};
        static const uint64_t f32s[] = {0, 0x80000000, 0x3f800000, 0xbf800000, 0x40000000, 0x3f000000,
                                        0x7f800000, 0x7fc00000, 0x00000001, 0x7f7fffff, 0x4f000000, 0x5f000000};
        uint64_t b = t == G_TY_F64 ? (chance(g, 70) ? f64s[below(g, COUNT(f64s))] : rnd(g))
                                   : (chance(g, 70) ? f32s[below(g, COUNT(f32s))] : rnd(g) & 0xffffffffu);
        e = g_b_fconst(&g->b, t, b, &v);
    } else {
        unsigned w = bits(g, t);
        uint64_t lo = const_bits(g), hi = w == 128 ? const_bits(g) : 0;
        if (w < 64) lo &= (1ull << w) - 1;
        e = g_b_iconst(&g->b, t, lo, hi, &v);
    }
    if (e != G_OK && g->err == G_OK) g->err = e;
    count(g, G_CONST, false);
    return v;
}

static g_val iconst(gen *g, g_ty t, uint64_t lo) {
    g_val v = {G_NONE};
    g_err e = g_b_iconst(&g->b, t, lo, 0, &v);
    if (e != G_OK && g->err == G_OK) g->err = e;
    count(g, G_CONST, false);
    return v;
}

/* A value of type t from the pool, or a new constant. */
static g_val pick(gen *g, g_ty t) {
    uint32_t seen = 0, chosen = G_NONE;
    for (uint32_t k = 0; k < g->npool; k++)
        if (g->pty[k] == t && below(g, ++seen) == 0) chosen = k;
    if (chosen != G_NONE && chance(g, 85)) return g->pool[chosen];
    g_val v = make_const(g, t);
    add(g, v, t);
    return v;
}

/* With ints_only, i1 .. i64 only; with no_wide, those and the floats; the draws are as before
 * otherwise, so seeds keep their modules. */
static g_ty any_lanes(gen *g) { return (g_ty)(G_TY_V16I8 + below(g, 6)); }
static g_ty any_num(gen *g) {
    if (g->lanes && !g->head && chance(g, 25)) return any_lanes(g);
    if (g->no_wide) {
        uint32_t k = below(g, COUNT(NUMS) - 1);
        return k < 5 ? INTS[k] : NUMS[k + 1];
    }
    return g->ints_only ? INTS[below(g, 5)] : NUMS[below(g, COUNT(NUMS))];
}
static bool narrow_ints(const gen *g) { return g->ints_only || g->no_wide; }
static g_ty any_int(gen *g) { return narrow_ints(g) ? INTS[below(g, 5)] : INTS[below(g, COUNT(INTS))]; }
/* i32, i64 (and i128) */
static g_ty wide_int(gen *g) { return INTS[3 + below(g, narrow_ints(g) ? 2 : 3)]; }
static g_ty any_float(gen *g) { return chance(g, 50) ? G_TY_F32 : G_TY_F64; }

/* ---- plain statements ------------------------------------------------------------------- */

static void s_int(gen *g) {
    static const g_op bin[] = {G_ADD, G_SUB, G_MUL, G_MULHI_S, G_MULHI_U, G_AND, G_OR, G_XOR,
                               G_SHL, G_SHR_S, G_SHR_U, G_ROTL};
    static const g_op un[] = {G_CLZ, G_CTZ, G_POPCNT, G_BSWAP};
    static const g_op ovf[] = {G_ADDO_S, G_ADDO_U, G_SUBO_S, G_SUBO_U, G_MULO_S, G_MULO_U};
    g_ty t = any_int(g);
    g_val x = pick(g, t), y = pick(g, t), v, o;
    uint32_t which = below(g, 10);
    if (which < 6) {
        g_op op = bin[below(g, COUNT(bin))];
        g_val a[] = {x, y};
        TRY(g_b_pure(&g->b, op, a, 2, &v));
        count(g, op, false);
        add(g, v, t);
    } else if (which < 8) {
        g_op op = un[below(g, COUNT(un))];
        TRY(g_b_pure(&g->b, op, &x, 1, &v));
        count(g, op, false);
        add(g, v, t);
    } else {
        g_op op = ovf[below(g, COUNT(ovf))];
        TRY(g_b_ovf(&g->b, op, x, y, &v, &o));
        count(g, op, false);
        add(g, v, t);
        add(g, o, G_TY_I1);
    }
}

/* x op y on a fresh constant y2: one pure node of y's type */
static g_val bin_const(gen *g, g_op op, g_val y, g_ty t, uint64_t lo, uint64_t hi) {
    g_val c = {G_NONE}, v = {G_NONE};
    g_err e = g_b_iconst(&g->b, t, lo, hi, &c);
    count(g, G_CONST, false);
    g_val a[] = {y, c};
    if (e == G_OK) e = g_b_pure(&g->b, op, a, 2, &v);
    count(g, op, false);
    if (e != G_OK && g->err == G_OK) g->err = e;
    return v;
}

/* Mostly on a divisor made odd and positive (neither 0 nor -1), where the .nt form's proof
 * holds; sometimes on any divisor, in the trapping form. */
static void s_div(gen *g) {
    static const g_op ops[] = {G_DIV_S, G_DIV_U, G_REM_S, G_REM_U};
    g_ty t = INTS[1 + below(g, COUNT(INTS) - (narrow_ints(g) ? 2 : 1))]; /* i1 divides only by 0 or -1 */
    g_op op = ops[below(g, 4)];
    g_val x = pick(g, t), y = pick(g, t), v;
    uint32_t how = below(g, 20);
    if (how < 19) {
        unsigned w = bits(g, t);
        uint64_t mlo = w >= 64 ? ~0ull >> (w == 64) : (1ull << (w - 1)) - 1, mhi = w == 128 ? ~0ull >> 1 : 0;
        if (w == 128) mlo = ~0ull;
        y = bin_const(g, G_AND, bin_const(g, G_OR, y, t, 1, 0), t, mlo, mhi);
    }
    if (how < 10) {
        TRY(g_b_divnt(&g->b, op, x, y, &v));
        count(g, op, true);
    } else {
        TRY(g_b_divst(&g->b, op, x, y, g->st, &v, &g->st));
        count(g, op, false);
    }
    add(g, v, t);
}

/* A float made a number in [lo, hi]: NaN becomes 0, then min and max. */
static g_val clamp(gen *g, g_val x, g_ty t, int lo, int hi) {
    uint64_t bl, bh, bz = 0;
    if (t == G_TY_F64) {
        double a = lo, b = hi;
        memcpy(&bl, &a, 8);
        memcpy(&bh, &b, 8);
    } else {
        float a = (float)lo, b = (float)hi;
        uint32_t ua, ub;
        memcpy(&ua, &a, 4);
        memcpy(&ub, &b, 4);
        bl = ua;
        bh = ub;
    }
    g_val z = {G_NONE}, l = {G_NONE}, h = {G_NONE}, nan = {G_NONE}, v = {G_NONE}, w = {G_NONE}, u = {G_NONE};
    g_err e = g_b_fconst(&g->b, t, bz, &z);
    if (e == G_OK) e = g_b_fconst(&g->b, t, bl, &l);
    if (e == G_OK) e = g_b_fconst(&g->b, t, bh, &h);
    if (e == G_OK) e = g_b_fcmp(&g->b, G_FCMP_UNO, x, x, &nan);
    if (e == G_OK) e = g_b_select(&g->b, nan, z, x, &v);
    g_val a1[] = {v, l};
    if (e == G_OK) e = g_b_pure(&g->b, G_FMAX, a1, 2, &w);
    g_val a2[] = {w, h};
    if (e == G_OK) e = g_b_pure(&g->b, G_FMIN, a2, 2, &u);
    if (e != G_OK && g->err == G_OK) g->err = e;
    count(g, G_CONST, false);
    count(g, G_CONST, false);
    count(g, G_CONST, false);
    count(g, G_FCMP, false);
    count(g, G_SELECT, false);
    count(g, G_FMAX, false);
    count(g, G_FMIN, false);
    return u;
}

/* x, with any NaN made the one quiet NaN +qNaN: a NaN's sign and payload are open in G-IR
 * (an implementation may give any), so none reaches memory or an integer, where it would
 * show. */
static g_val no_nan_bits(gen *g, g_val x, g_ty t) {
    g_val nan = {G_NONE}, q = {G_NONE}, v = {G_NONE};
    g_err e = g_b_fcmp(&g->b, G_FCMP_UNO, x, x, &nan);
    if (e == G_OK) e = g_b_fconst(&g->b, t, t == G_TY_F64 ? 0x7ff8000000000000ull : 0x7fc00000ull, &q);
    if (e == G_OK) e = g_b_select(&g->b, nan, q, x, &v);
    if (e != G_OK && g->err == G_OK) g->err = e;
    count(g, G_FCMP, false);
    count(g, G_CONST, false);
    count(g, G_SELECT, false);
    return v;
}

static void s_float(gen *g) {
    static const g_op bin[] = {G_FADD, G_FSUB, G_FMUL, G_FDIV, G_FMIN, G_FMAX};
    static const g_op un[] = {G_FSQRT, G_FNEG, G_FABS};
    g_ty t = any_float(g);
    g_val x = pick(g, t), v;
    g_op op;
    if (chance(g, 70)) {
        op = bin[below(g, COUNT(bin))];
        g_val a[] = {x, pick(g, t)};
        TRY(g_b_pure(&g->b, op, a, 2, &v));
    } else {
        op = un[below(g, COUNT(un))];
        TRY(g_b_pure(&g->b, op, &x, 1, &v));
    }
    count(g, op, false);
    add(g, v, t);
}

/* The integer lanes of t's shape. */
static g_ty int_lanes(g_ty t) { return t == G_TY_V4F32 ? G_TY_V4I32 : t == G_TY_V2F64 ? G_TY_V2I64 : t; }

/* no_nan_bits, lane by lane. */
static g_val no_nan_lanes(gen *g, g_val x, g_ty t) {
    g_val m = {G_NONE}, k = {G_NONE}, q = {G_NONE}, v = {G_NONE}, a[] = {x, x};
    g_ty mt = int_lanes(t);
    g_node n;
    g_err e = g_b_op(&g->b, G_VFCMP, G_FCMP_UNO, 0, a, 2, &mt, 1, 0, &n);
    if (e == G_OK) m = g_node_result(g->m, n, 0);
    uint64_t w = t == G_TY_V2F64 ? 0x7ff8000000000000ull : 0x7fc000007fc00000ull;
    if (e == G_OK) e = g_b_iconst(&g->b, G_TY_I128, w, w, &k);
    if (e == G_OK) e = g_b_conv(&g->b, G_BITCAST, k, t, &q);
    g_val s[] = {m, q, x};
    if (e == G_OK) e = g_b_op(&g->b, G_VSEL, 0, 0, s, 3, &t, 1, 0, &n);
    if (e == G_OK) v = g_node_result(g->m, n, 0);
    if (e != G_OK && g->err == G_OK) g->err = e;
    count(g, G_VFCMP, false);
    count(g, G_CONST, false);
    count(g, G_BITCAST, false);
    count(g, G_VSEL, false);
    return v;
}

/* One operation on lanes. */
static void s_lanes(gen *g) {
    static const g_op ints[] = {G_ADD, G_SUB, G_MUL, G_AND, G_OR, G_XOR};
    static const g_op flts[] = {G_FADD, G_FSUB, G_FMUL, G_FDIV, G_FMIN, G_FMAX}, un[] = {G_FSQRT, G_FNEG, G_FABS};
    g_ty t = any_lanes(g), e = g_ty_elem(t), r = t;
    bool fl = g_ty_is_float(e);
    uint32_t which = below(g, 10), n = 2, sub = 0;
    g_op op;
    g_val a[3] = {pick(g, t), {G_NONE}, {G_NONE}};
    if (which < 3) {
        op = fl ? flts[below(g, 6)] : ints[below(g, 6)];
        if (fl && chance(g, 30)) op = un[below(g, 3)], n = 1;
        if (n == 2) a[1] = pick(g, t);
    } else if (which == 3) {
        op = fl ? G_VFCMP : G_VICMP;
        sub = below(g, fl ? G_FCMP_COUNT : G_ICMP_COUNT);
        a[1] = pick(g, t);
        r = int_lanes(t);
    } else if (which == 4) {
        op = G_VSEL;
        n = 3;
        a[1] = a[0];
        a[0] = pick(g, int_lanes(t));
        a[2] = pick(g, t);
    } else if (which == 5) {
        op = G_SPLAT;
        n = 1;
        a[0] = pick(g, e);
    } else if (which == 6) {
        op = G_EXTRACT;
        n = 1;
        sub = below(g, g_ty_lanes(t));
        r = e;
    } else if (which == 7) {
        op = G_INSERT;
        sub = below(g, g_ty_lanes(t));
        a[1] = pick(g, e);
    } else if (which == 8) {
        op = G_SHUFFLE;
        r = G_TY_V16I8;
        a[0] = pick(g, r);
        a[1] = chance(g, 60) ? make_const(g, r) : pick(g, r);
    } else { /* the same bits as other lanes, or as an i128 */
        op = G_BITCAST;
        n = 1;
        r = !g->no_wide && chance(g, 30) ? G_TY_I128 : any_lanes(g);
        if (r == t) return;
        if (fl) a[0] = no_nan_lanes(g, a[0], t);
    }
    g_node node;
    TRY(g_b_op(&g->b, op, sub, 0, a, n, &r, 1, 0, &node));
    count(g, op, false);
    add(g, g_node_result(g->m, node, 0), r);
}

static void s_cmp(gen *g) {
    g_val v;
    if (g->ints_only || chance(g, 60)) {
        g_ty t = any_int(g);
        g_icmp p = (g_icmp)below(g, G_ICMP_COUNT);
        g_val x = pick(g, t), y = pick(g, t);
        TRY(g_b_icmp(&g->b, p, x, y, &v));
        count(g, G_ICMP, false);
    } else {
        g_ty t = any_float(g);
        g_fcmp p = (g_fcmp)below(g, G_FCMP_COUNT);
        g_val x = pick(g, t), y = pick(g, t);
        TRY(g_b_fcmp(&g->b, p, x, y, &v));
        count(g, G_FCMP, false);
    }
    add(g, v, G_TY_I1);
}

static void s_select(gen *g) {
    g_ty t = any_num(g);
    g_val c = pick(g, G_TY_I1), x = pick(g, t), y = pick(g, t), v;
    TRY(g_b_select(&g->b, c, x, y, &v));
    count(g, G_SELECT, false);
    add(g, v, t);
}

static void s_conv(gen *g) {
    g_val v;
    uint32_t which = g->ints_only ? 0 : below(g, 6);
    if (which == 0 || which == 1) { /* zext / sext / trunc between integers */
        g_ty a = any_int(g), b = any_int(g);
        if (a == b) return;
        g_op op = bits(g, b) < bits(g, a) ? G_TRUNC : (chance(g, 50) ? G_ZEXT : G_SEXT);
        TRY(g_b_conv(&g->b, op, pick(g, a), b, &v));
        count(g, op, false);
        add(g, v, b);
    } else if (which == 2) {
        g_ty a = any_int(g), b = any_float(g);
        g_op op = chance(g, 50) ? G_ITOF_S : G_ITOF_U;
        TRY(g_b_conv(&g->b, op, pick(g, a), b, &v));
        count(g, op, false);
        add(g, v, b);
    } else if (which == 3) { /* mostly clamped into i8's range (the .nt proof holds), else may trap */
        g_ty a = any_float(g), b = INTS[1 + below(g, COUNT(INTS) - (g->no_wide ? 2 : 1))];
        g_op op = chance(g, 50) ? G_FCVT_S : G_FCVT_U;
        g_val x = pick(g, a);
        uint32_t how = below(g, 20);
        if (how < 19) x = clamp(g, x, a, op == G_FCVT_S ? -100 : 0, 100);
        if (how < 10) {
            g_node node;
            g_ty r[] = {b};
            TRY(g_b_op(&g->b, op, 0, G_NF_NT, &x, 1, r, 1, 0, &node));
            count(g, op, true);
            v = g_node_result(g->m, node, 0);
        } else {
            TRY(g_b_fcvt(&g->b, op, x, b, g->st, &v, &g->st));
            count(g, op, false);
        }
        add(g, v, b);
    } else if (which == 4) {
        bool ext = chance(g, 50);
        g_ty a = ext ? G_TY_F32 : G_TY_F64, b = ext ? G_TY_F64 : G_TY_F32;
        TRY(g_b_conv(&g->b, ext ? G_FEXT : G_FTRUNC, pick(g, a), b, &v));
        count(g, ext ? G_FEXT : G_FTRUNC, false);
        add(g, v, b);
    } else {
        static const g_ty pairs[][2] = {{G_TY_I32, G_TY_F32}, {G_TY_F32, G_TY_I32},
                                        {G_TY_I64, G_TY_F64}, {G_TY_F64, G_TY_I64}};
        uint32_t k = below(g, 4);
        g_val x = pick(g, pairs[k][0]);
        if (g_ty_is_float(pairs[k][0])) x = no_nan_bits(g, x, pairs[k][0]);
        TRY(g_b_conv(&g->b, G_BITCAST, x, pairs[k][1], &v));
        count(g, G_BITCAST, false);
        add(g, v, pairs[k][1]);
    }
}

/* A masked value, the fact of its range (always true), and a check the fact may decide. */
static void s_fact(gen *g) {
    static const g_icmp over[] = {G_ICMP_UGT, G_ICMP_UGE, G_ICMP_SGT, G_ICMP_SGE};
    g_ty t = INTS[3 + below(g, 2)]; /* i32, i64 */
    uint64_t top = (UINT64_C(2) << below(g, 6)) - 1;
    g_val x = pick(g, t), m, k, v, c;
    TRY(g_b_iconst(&g->b, t, top, 0, &m));
    count(g, G_CONST, false);
    g_val a[] = {x, m};
    TRY(g_b_pure(&g->b, G_AND, a, 2, &v));
    count(g, G_AND, false);
    TRY(g_b_fact(&g->b, v, 0, top, 1000 + below(g, 1000)));
    count(g, G_FACT, false);
    add(g, v, t);
    TRY(g_b_iconst(&g->b, t, chance(g, 75) ? top + below(g, 3) : below(g, (uint32_t)top + 1), 0, &k));
    count(g, G_CONST, false);
    TRY(g_b_icmp(&g->b, over[below(g, 4)], v, k, &c));
    count(g, G_ICMP, false);
    TRY(g_b_trapif(&g->b, c, g->traps[below(g, g->ntraps)], g->st, &g->st));
    count(g, G_TRAPIF, false);
}

/* trapif on a condition that holds rarely: a value equal to a random constant */
static void s_trapif(gen *g) {
    if (g->ntraps == 0) return;
    if (chance(g, 50)) { s_fact(g); return; }
    g_ty t = wide_int(g);
    g_val x = pick(g, t), k = make_const(g, t), c;
    TRY(g_b_icmp(&g->b, G_ICMP_EQ, x, k, &c));
    count(g, G_ICMP, false);
    TRY(g_b_trapif(&g->b, c, g->traps[below(g, g->ntraps)], g->st, &g->st));
    count(g, G_TRAPIF, false);
}

/* ---- memory ----------------------------------------------------------------------------- */

static void s_slot(gen *g) {
    if (g->nslots == SLOT_MAX) return;
    static const uint64_t sizes[] = {8, 16, 24, 32, 64};
    uint64_t size = sizes[below(g, COUNT(sizes))];
    g_val p;
    TRY(g_b_slot(&g->b, size, 16, g->st, &p, &g->st));
    count(g, G_SLOT, false);
    g->slots[g->nslots++] = (place){p, size, (uint8_t)(1 + g->nslots % 3)};
}

/* A pointer `off` bytes into place k. */
static g_val at(gen *g, uint32_t k, uint64_t off) {
    if (off == 0 && chance(g, 50)) return g->slots[k].p;
    g_val a[] = {g->slots[k].p, iconst(g, g->pint, off)}, q = {G_NONE};
    g_err e = g_b_pure(&g->b, G_PTRADD, a, 2, &q);
    if (e != G_OK && g->err == G_OK) g->err = e;
    count(g, G_PTRADD, false);
    return q;
}

static unsigned mem_bytes(gen *g, g_ty t) { return (bits(g, t) + 7) / 8; }

static void s_mem(gen *g) {
    if (g->nslots == 0) {
        s_slot(g);
        return;
    }
    if (g->swaps && chance(g, 25)) { /* what the place holds is nobody's to read: a slot for it alone */
        g_val p;
        TRY(g_b_slot(&g->b, 64, 16, g->st, &p, &g->st));
        TRY(g_b_swapctx(&g->b, p, p, g->st, &g->st));
        count(g, G_SLOT, false);
        count(g, G_SWAPCTX, false);
    }
    uint32_t k = below(g, g->nslots);
    uint64_t size = g->slots[k].size;
    uint32_t which = below(g, 10);
    if (which < 6) { /* load or store */
        g_ty t = g->ints_only ? INTS[1 + below(g, 4)] : g->no_wide || (g->lanes && chance(g, 30)) ? any_num(g) : NUMS[1 + below(g, COUNT(NUMS) - 1)];
        if (t == G_TY_I1) t = G_TY_I8;
        unsigned n = mem_bytes(g, t);
        if (n > size) return;
        uint64_t off = (uint64_t)below(g, (uint32_t)(size / n)) * n;
        uint32_t align = chance(g, 50) ? n : 1;
        g_val q = at(g, k, off), v;
        uint8_t cls = align == 1 && n > 1 ? 0 : g->slots[k].cls; /* a slot keeps to its class: the statements hold */
        if (which < 3) {
            TRY(g_b_load(&g->b, t, q, align, g->st, &v, &g->st));
            g_mod_node(g->m, (g_node){g_mod_val(g->m, v)->at})->sub = cls;
            count(g, G_LOAD, false);
            add(g, v, t);
        } else {
            g_val x = pick(g, t);
            if (g_ty_is_float(t)) x = no_nan_bits(g, x, t);
            else if (g_ty_is_lane(t) && int_lanes(t) != t) x = no_nan_lanes(g, x, t);
            TRY(g_b_store(&g->b, q, x, align, g->st, &g->st));
            g_mod_node(g->m, (g_node){g_mod_val(g->m, g->st)->at})->sub = cls;
            count(g, G_STORE, false);
        }
    } else if (which < 8) { /* memset, or memcpy between places or within one, never overlapping */
        uint32_t k2 = below(g, g->nslots);
        uint64_t n = 1 + below(g, (uint32_t)size);
        g_node node;
        if (which == 6) {
            g_val dst = at(g, k, 0), byte = pick(g, G_TY_I8), len = iconst(g, g->pint, n);
            g_val a[] = {dst, byte, len, g->st};
            g_ty r[] = {G_TY_ST};
            TRY(g_b_op(&g->b, G_MEMSET, 0, 0, a, 4, r, 1, 0, &node));
            count(g, G_MEMSET, false);
        } else {
            uint64_t s2 = g->slots[k2].size, o1 = 0, o2 = 0;
            if (k2 == k) {
                if (size < 2) return;
                n = 1 + below(g, (uint32_t)(size / 2));
                o2 = n + below(g, (uint32_t)(size - 2 * n + 1)); /* [0, n) and [o2, o2 + n) */
            } else if (n > s2) {
                n = s2;
            }
            g_val dst = at(g, k, o1), src = at(g, k2, o2), len = iconst(g, g->pint, n);
            g_val a[] = {dst, src, len, g->st};
            g_ty r[] = {G_TY_ST};
            TRY(g_b_op(&g->b, G_MEMCPY, 0, 0, a, 4, r, 1, 0, &node));
            count(g, G_MEMCPY, false);
        }
        g->st = g_node_result(g->m, node, 0);
    } else if (which == 8 && chance(g, 40)) { /* some bytes of a place, which are there */
        const uint64_t off = below(g, (uint32_t)size + 1);
        const g_val p = at(g, k, off);
        TRY(g_b_readable(&g->b, p, iconst(g, G_TY_I64, below(g, (uint32_t)(size - off) + 1))));
        count(g, G_READABLE, false);
    } else if (g->ints_only) {
        return;
    } else { /* atomics on i8 .. i64 at their own alignment */
        static const g_ty at_t[] = {G_TY_I8, G_TY_I16, G_TY_I32, G_TY_I64};
        g_ty t = at_t[below(g, 4)];
        unsigned n = mem_bytes(g, t);
        if (n > size) return;
        g_val q = at(g, k, (uint64_t)below(g, (uint32_t)(size / n)) * n);
        g_node node;
        uint32_t kind = below(g, 5);
        g_order o = (g_order)below(g, G_ORDER_COUNT);
        if (kind == 0) {
            if (o == G_ORDER_RELEASE || o == G_ORDER_ACQ_REL) o = G_ORDER_ACQUIRE;
            g_val a[] = {q, g->st};
            g_ty r[] = {t, G_TY_ST};
            TRY(g_b_op(&g->b, G_ALOAD, o, 0, a, 2, r, 2, 0, &node));
            count(g, G_ALOAD, false);
            add(g, g_node_result(g->m, node, 0), t);
            g->st = g_node_result(g->m, node, 1);
        } else if (kind == 1) {
            if (o == G_ORDER_ACQUIRE || o == G_ORDER_ACQ_REL) o = G_ORDER_RELEASE;
            g_val a[] = {q, pick(g, t), g->st};
            g_ty r[] = {G_TY_ST};
            TRY(g_b_op(&g->b, G_ASTORE, o, 0, a, 3, r, 1, 0, &node));
            count(g, G_ASTORE, false);
            g->st = g_node_result(g->m, node, 0);
        } else if (kind == 2) {
            g_val a[] = {q, pick(g, t), g->st};
            g_ty r[] = {t, G_TY_ST};
            TRY(g_b_op(&g->b, G_ARMW, g_rmw_sub((g_rmw)below(g, G_RMW_COUNT), o), 0, a, 3, r, 2, 0, &node));
            count(g, G_ARMW, false);
            add(g, g_node_result(g->m, node, 0), t);
            g->st = g_node_result(g->m, node, 1);
        } else if (kind == 3) {
            g_val want = pick(g, t), put = pick(g, t);
            g_val a[] = {q, want, put, g->st};
            g_ty r[] = {t, G_TY_I1, G_TY_ST};
            TRY(g_b_op(&g->b, G_ACAS, o, 0, a, 4, r, 3, 0, &node));
            count(g, G_ACAS, false);
            add(g, g_node_result(g->m, node, 0), t);
            add(g, g_node_result(g->m, node, 1), G_TY_I1);
            g->st = g_node_result(g->m, node, 2);
        } else {
            g_val a[] = {g->st};
            g_ty r[] = {G_TY_ST};
            TRY(g_b_op(&g->b, G_FENCE, o, 0, a, 1, r, 1, 0, &node));
            count(g, G_FENCE, false);
            g->st = g_node_result(g->m, node, 0);
        }
    }
}

/* ---- calls ------------------------------------------------------------------------------ */

/* A function made before this one whose charge still fits, or G_NONE. */
static uint32_t callee(gen *g, const g_ty *want, uint32_t nwant) {
    uint32_t seen = 0, chosen = G_NONE;
    for (uint32_t f = 0; f < g->self; f++) {
        const func *fi = &g->funcs[f];
        if (g->cost + g->mult * (fi->cost + 1) > G_GEN_MAX_COST) continue;
        if (want && (fi->nr != nwant || memcmp(fi->results, want, nwant * sizeof(g_ty)) != 0)) continue;
        if (below(g, ++seen) == 0) chosen = f;
    }
    return chosen;
}

static uint32_t call_args(gen *g, const func *fi, g_val *a) {
    for (uint32_t k = 0; k < fi->np; k++) a[k] = pick(g, fi->params[k]);
    a[fi->np] = g->st;
    return fi->np + 1;
}

static void s_call(gen *g) {
    uint32_t f = callee(g, nullptr, 0);
    if (f == G_NONE) return;
    const func *fi = &g->funcs[f];
    g_val a[PARAM_MAX + 1];
    uint32_t na = call_args(g, fi, a);
    g_node node;
    TRY(g_b_call(&g->b, fi->sym, a, na, &node));
    count(g, G_CALL, false);
    g->cost += g->mult * fi->cost;
    for (uint32_t k = 0; k < fi->nr; k++) add(g, g_node_result(g->m, node, k), fi->results[k]);
    g->st = g_node_result(g->m, node, fi->nr);
}

/* ---- regions ---------------------------------------------------------------------------- */

static void stmts(gen *g, unsigned n);

/* Result types of a region: up to RES_REGION numbers, then the state token. */
static uint32_t region_types(gen *g, g_ty *rt) {
    uint32_t n = below(g, RES_REGION + 1);
    for (uint32_t k = 0; k < n; k++) rt[k] = any_num(g);
    rt[n] = G_TY_ST;
    return n + 1;
}

/* Builds region r from token `in`, then ends it with exit `depth` giving rt's values. */
static void arm(gen *g, g_region r, g_val in, const g_ty *rt, uint32_t nr, uint32_t depth) {
    uint32_t np = g->npool, ns = g->nslots;
    g_b_at(&g->b, r);
    g->st = in;
    g->depth++;
    stmts(g, 1 + below(g, g->max_stmts));
    g->depth--;
    g_val out[RES_REGION + 1];
    for (uint32_t k = 0; k + 1 < nr; k++) out[k] = pick(g, rt[k]);
    out[nr - 1] = g->st;
    g->npool = np;
    g->nslots = ns;
    TRY(g_b_exit(&g->b, depth, out, nr));
    seen(g, G_EXIT);
}

static void results_of(gen *g, g_node node, const g_ty *rt, uint32_t nr) {
    for (uint32_t k = 0; k + 1 < nr; k++) add(g, g_node_result(g->m, node, k), rt[k]);
    g->st = g_node_result(g->m, node, nr - 1);
}

static void s_if(gen *g) {
    g_region here = g->b.at, th, el;
    g_ty rt[RES_REGION + 1];
    uint32_t nr = region_types(g, rt);
    g_val in = g->st, c;
    bool rare = g->ntraps && chance(g, 15); /* then-arm traps, behind a rare condition */
    if (rare) {
        g_ty t = wide_int(g);
        g_val x = pick(g, t), k = make_const(g, t);
        TRY(g_b_icmp(&g->b, G_ICMP_EQ, x, k, &c));
        count(g, G_ICMP, false);
    } else {
        c = pick(g, G_TY_I1);
    }
    g_node node;
    TRY(g_b_if(&g->b, c, rt, nr, &node, &th, &el));
    count(g, G_IF, false);
    if (rare) {
        g_b_at(&g->b, th);
        TRY(g_b_trap(&g->b, g->traps[below(g, g->ntraps)], in));
        count(g, G_TRAP, false);
    } else {
        arm(g, th, in, rt, nr, 0);
    }
    arm(g, el, in, rt, nr, 0);
    g_b_at(&g->b, here);
    results_of(g, node, rt, nr);
}

/* `a || b` as front ends write it: an if one arm of which gives a constant, then an if on that. What the
 * first gives besides is seen in the second alone, but for one time in eight. */
static void s_short(gen *g) {
    g_region here = g->b.at, arms[2], ways[2];
    g_ty t = INTS[below(g, 5)], rt[RES_REGION + 1]; /* i1 .. i64 */
    uint32_t nr = 1 + region_types(g, rt);
    if (nr > RES_REGION + 1) nr = RES_REGION + 1, rt[nr - 1] = G_TY_ST;
    else memmove(rt + 1, rt, (nr - 1) * sizeof *rt);
    rt[0] = t;
    g_val in = g->st, c = pick(g, G_TY_I1);
    unsigned which = below(g, 2);
    g_node first, second;
    TRY(g_b_if(&g->b, c, rt, nr, &first, &arms[0], &arms[1]));
    count(g, G_IF, false);
    for (unsigned k = 0; k < 2; k++) {
        uint32_t np = g->npool, ns = g->nslots;
        if (k != which) {
            arm(g, arms[k], in, rt, nr, 0);
            continue;
        }
        g_b_at(&g->b, arms[k]);
        g->st = in;
        g->depth++;
        if (chance(g, 30)) stmts(g, 2);
        g->depth--;
        g_val out[RES_REGION + 1];
        out[0] = make_const(g, t);
        for (uint32_t j = 1; j + 1 < nr; j++) out[j] = pick(g, rt[j]);
        out[nr - 1] = g->st;
        g->npool = np;
        g->nslots = ns;
        TRY(g_b_exit(&g->b, 0, out, nr));
        seen(g, G_EXIT);
    }
    g_b_at(&g->b, here);
    uint32_t np = g->npool;
    g_val v = g_node_result(g->m, first, 0), q = v;
    results_of(g, first, rt, nr);
    if (g->npool > np && !chance(g, 12)) { /* the value itself only decides */
        g->pool[np] = g->pool[--g->npool];
        g->pty[np] = g->pty[g->npool];
    }
    if (t != G_TY_I1 || chance(g, 50)) {
        g_val k = make_const(g, t);
        TRY(g_b_icmp(&g->b, (g_icmp)below(g, G_ICMP_COUNT), v, k, &q));
        count(g, G_ICMP, false);
    }
    g_ty r2[RES_REGION + 1];
    uint32_t n2 = region_types(g, r2);
    in = g->st;
    TRY(g_b_if(&g->b, q, r2, n2, &second, &ways[0], &ways[1]));
    count(g, G_IF, false);
    arm(g, ways[0], in, r2, n2, 0);
    arm(g, ways[1], in, r2, n2, 0);
    g_b_at(&g->b, here);
    if (!chance(g, 12)) g->npool = np;
    results_of(g, second, r2, n2);
}

static void s_switch(gen *g) {
    g_region here = g->b.at, first;
    g_ty rt[RES_REGION + 1];
    uint32_t nr = region_types(g, rt);
    g_ty t = INTS[1 + below(g, 4)]; /* i8 .. i64 */
    uint32_t ncase = 1 + below(g, 3);
    uint64_t cases[3];
    for (uint32_t k = 0; k < ncase; k++) cases[k] = k + (uint64_t)below(g, 2) * 4; /* differ: k, or k + 4 */
    g_val in = g->st;
    g_node node;
    TRY(g_b_switch(&g->b, pick(g, t), cases, ncase, rt, nr, &node, &first));
    count(g, G_SWITCH, false);
    for (uint32_t k = 0; k <= ncase; k++) arm(g, (g_region){first.i + k}, in, rt, nr, 0);
    g_b_at(&g->b, here);
    results_of(g, node, rt, nr);
}

/* `if c { exit 1 (values, token) } else { yield }`: leaves the region around the if early. */
static void early_exit(gen *g, g_val c, const g_val *out, uint32_t n) {
    g_region here = g->b.at, th, el;
    g_node node;
    TRY(g_b_if(&g->b, c, nullptr, 0, &node, &th, &el));
    count(g, G_IF, false);
    g_b_at(&g->b, th);
    TRY(g_b_exit(&g->b, 1, out, n));
    seen(g, G_EXIT);
    g_b_at(&g->b, el);
    TRY(g_b_exit(&g->b, 0, nullptr, 0));
    seen(g, G_EXIT);
    g_b_at(&g->b, here);
}

static void s_block(gen *g) {
    g_region here = g->b.at, body;
    g_ty rt[RES_REGION + 1];
    uint32_t nr = region_types(g, rt);
    g_node node;
    TRY(g_b_block(&g->b, rt, nr, &node, &body));
    count(g, G_BLOCK, false);
    if (chance(g, 50)) { /* an early exit first */
        uint32_t np = g->npool, ns = g->nslots;
        g_b_at(&g->b, body);
        g_val out[RES_REGION + 1];
        for (uint32_t k = 0; k + 1 < nr; k++) out[k] = pick(g, rt[k]);
        out[nr - 1] = g->st;
        early_exit(g, pick(g, G_TY_I1), out, nr);
        if (g->err != G_OK) return;
        g->npool = np;
        g->nslots = ns;
    }
    arm(g, body, g->st, rt, nr, 0);
    g_b_at(&g->b, here);
    results_of(g, node, rt, nr);
}

static void s_loop(gen *g) {
    uint64_t trips = below(g, 7);
    if (g->cost + g->mult * (trips + 1) * 8 > G_GEN_MAX_COST) return;
    g_region here = g->b.at, body;
    uint32_t ncarry = below(g, RES_REGION + 1);
    g_ty rt[RES_REGION + 1], pt[RES_REGION + 2];
    g_val init[RES_REGION + 2];
    pt[0] = G_TY_I64;
    init[0] = iconst(g, G_TY_I64, 0);
    for (uint32_t k = 0; k < ncarry; k++) {
        rt[k] = pt[k + 1] = any_num(g);
        init[k + 1] = pick(g, rt[k]);
    }
    rt[ncarry] = pt[ncarry + 1] = G_TY_ST;
    init[ncarry + 1] = g->st;
    uint32_t nr = ncarry + 1, np = ncarry + 2;
    g_val limit = iconst(g, G_TY_I64, trips);
    g_node node;
    TRY(g_b_loop(&g->b, init, np, rt, nr, &node, &body));
    count(g, G_LOOP, false);

    uint32_t pool0 = g->npool, slots0 = g->nslots;
    uint64_t mult0 = g->mult;
    g->mult *= trips + 1;
    g_b_at(&g->b, body);
    g_val i = g_region_param(g->m, body, 0), done, out[RES_REGION + 1];
    for (uint32_t k = 0; k < ncarry; k++) {
        out[k] = g_region_param(g->m, body, k + 1);
        add(g, out[k], rt[k]);
    }
    g->st = out[ncarry] = g_region_param(g->m, body, ncarry + 1);
    TRY(g_b_icmp(&g->b, G_ICMP_UGE, i, limit, &done));
    count(g, G_ICMP, false);
    early_exit(g, done, out, nr);
    if (g->err != G_OK) return;
    g->depth++;
    stmts(g, 1 + below(g, g->max_stmts));
    g->depth--;
    g_val one = iconst(g, G_TY_I64, 1), a[] = {i, one}, next[RES_REGION + 2];
    TRY(g_b_pure(&g->b, G_ADD, a, 2, &next[0]));
    count(g, G_ADD, false);
    for (uint32_t k = 0; k < ncarry; k++) next[k + 1] = pick(g, rt[k]);
    next[ncarry + 1] = g->st;
    TRY(g_b_next(&g->b, next, np));
    count(g, G_NEXT, false);
    g->npool = pool0;
    g->nslots = slots0;
    g->mult = mult0;
    g_b_at(&g->b, here);
    results_of(g, node, rt, nr);
}

static void stmts(gen *g, unsigned n) {
    for (unsigned k = 0; k < n && g->err == G_OK; k++) {
        uint32_t w = below(g, 100);
        bool deep = g->depth >= g->max_depth;
        if (g->lanes && chance(g, 35)) s_lanes(g);
        else if (w < 22) s_int(g);
        else if (w < 30) {
            if (g->ints_only) s_int(g);
            else s_float(g);
        }
        else if (w < 38) s_cmp(g);
        else if (w < 42) s_select(g);
        else if (w < 50) s_conv(g);
        else if (w < 54) s_div(g);
        else if (w < 56) s_trapif(g);
        else if (w < 60) s_slot(g);
        else if (w < 74) s_mem(g);
        else if (w < 79) s_call(g);
        else if (deep) s_int(g);
        else if (w < 83) s_if(g);
        else if (w < 86) s_short(g);
        else if (w < 90) s_switch(g);
        else if (w < 94) s_block(g);
        else s_loop(g);
    }
}

/* ---- functions and the module ----------------------------------------------------------- */

static void function(gen *g, uint32_t f) {
    func *fi = &g->funcs[f];
    bool tail_ok = f > 0 && chance(g, 25) && !(g->lanes && g->last);
    if (tail_ok) { /* the results of an earlier function, so it can be tail-called */
        const func *o = &g->funcs[below(g, f)];
        fi->nr = o->nr;
        memcpy(fi->results, o->results, sizeof fi->results);
    } else {
        fi->nr = below(g, g->max_results + 1);
        g->head = g->last;
        for (uint32_t k = 0; k < fi->nr; k++) fi->results[k] = any_num(g);
    }
    fi->np = below(g, g->max_params + 1);
    g->head = g->last;
    for (uint32_t k = 0; k < fi->np; k++) fi->params[k] = any_num(g);
    g->head = false;
    fi->params[fi->np] = fi->results[fi->nr] = G_TY_ST;

    g_ftype ft;
    TRY(g_mod_ftype(g->m, fi->params, fi->np + 1, fi->results, fi->nr + 1, &ft));
    char name[16];
    int len = snprintf(name, sizeof name, "f%u", f);
    g_region body;
    TRY(g_mod_func(g->m, name, (size_t)len, ft, &fi->sym, &body));
    g_b_init(&g->b, g->m, body);
    g->self = f;
    g->npool = g->nslots = 0;
    g->depth = 0;
    g->mult = 1;
    g->cost = 0;
    for (uint32_t k = 0; k < fi->np; k++) add(g, g_region_param(g->m, body, k), fi->params[k]);
    g->st = g_region_param(g->m, body, fi->np);
    if (g->has_data && chance(g, 50)) {
        g_val p;
        TRY(g_b_symaddr(&g->b, g->data, &p));
        count(g, G_SYMADDR, false);
        g->slots[g->nslots++] = (place){p, 32, 0};
    }
    stmts(g, 1 + below(g, g->max_stmts * 2));
    if (g->err != G_OK) return;

    uint32_t t = tail_ok && chance(g, 60) ? callee(g, fi->results, fi->nr) : G_NONE;
    if (t != G_NONE) {
        g_val a[PARAM_MAX + 1];
        uint32_t na = call_args(g, &g->funcs[t], a);
        TRY(g_b_tailcall(&g->b, g->funcs[t].sym, a, na));
        count(g, G_TAILCALL, false);
        g->cost += g->funcs[t].cost;
    } else {
        g_val out[RES_MAX + 1];
        for (uint32_t k = 0; k < fi->nr; k++) out[k] = pick(g, fi->results[k]);
        out[fi->nr] = g->st;
        TRY(g_b_return(&g->b, out, fi->nr + 1));
        count(g, G_RETURN, false);
    }
    fi->cost = g->cost;
}

g_err g_gen_mod(g_mod *m, uint64_t seed, const g_gen_opts *opts, g_gen_stats *stats) {
    g_gen_opts o = opts ? *opts : (g_gen_opts){0};
    gen gs = {.rng = seed, .stats = stats}, *g = &gs;
    unsigned pb = o.ptr_bits ? o.ptr_bits : (chance(g, 80) ? 64 : 32);
    g_err e = g_mod_init(m, pb == 32 ? 32 : 64);
    if (e != G_OK) return e;
    if ((o.ptr_bits && o.ptr_bits != 32 && o.ptr_bits != 64) || o.max_funcs > FUNC_MAX || o.max_params > PARAM_MAX ||
        o.max_results > RES_MAX)
        return G_ERR_INVALID_ARG;
    if (stats) memset(stats, 0, sizeof *stats);
    g->m = m;
    g->max_stmts = o.max_stmts ? o.max_stmts : 10;
    g->max_depth = o.max_depth ? o.max_depth : 3;
    g->max_params = o.max_params ? o.max_params : PARAM_DEFAULT;
    g->max_results = o.max_results ? o.max_results : RES_DEFAULT;
    g->ints_only = o.ints_only != 0;
    g->no_wide = o.floats != 0 && !g->ints_only;
    g->swaps = o.swaps != 0;
    g->lanes = o.lanes != 0 && !g->ints_only;
    g->pint = pb == 64 ? G_TY_I64 : G_TY_I32;
    uint32_t nf = 1 + below(g, o.max_funcs ? o.max_funcs : 4);

    g->ntraps = below(g, 4);
    for (uint32_t k = 0; k < g->ntraps; k++) {
        char msg[16];
        int len = snprintf(msg, sizeof msg, "trap %u", k + 1);
        if ((e = g_mod_trap(m, k + 1, msg, (size_t)len, 100 + (int32_t)k, &g->traps[k])) != G_OK) return e;
    }
    for (uint32_t a = 1; a < 3; a++) /* s_slot gives a slot one of three classes */
        for (uint32_t c = a + 1; c <= 3; c++)
            if ((e = g_mod_disjoint(m, a, c, 10 * a + c)) != G_OK) return e;
    if (chance(g, 60)) {
        unsigned char bytes[32];
        for (unsigned k = 0; k < 32; k++) bytes[k] = (unsigned char)rnd(g);
        if ((e = g_mod_data(m, "d", 1, 16, bytes, 32, &g->data)) != G_OK) return e;
        g->has_data = true;
    }
    for (uint32_t f = 0; f < nf && g->err == G_OK; f++) {
        g->last = f + 1 == nf;
        function(g, f);
        g->nfuncs = f + 1;
    }
    return g->err;
}
