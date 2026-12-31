/* Tests for the operation table (g_ops.inc): the rules every row must keep, names, shapes
 * and the `sub` tables. */
#include "g_ops.h"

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

#define RULE(op, cond)                                                                      \
    do {                                                                                    \
        checks++;                                                                           \
        if (!(cond)) {                                                                      \
            failures++;                                                                     \
            fprintf(stderr, "ops_test: %s breaks the rule: %s\n", g_op_name(op), #cond);    \
        }                                                                                   \
    } while (0)

static bool name_chars_ok(const char *s) {
    if (s[0] < 'a' || s[0] > 'z') return false;
    for (const char *p = s; *p; p++) {
        bool ok = (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '_';
        if (!ok) return false;
    }
    return true;
}

/* The rules of the table. Trap order (an operation that may trap takes the state token)
 * and one memory token (every memory operation takes it) are design decisions; the rest
 * keep the columns consistent with each other. */
static void test_rules(void) {
    for (unsigned i = 0; i < G_OP_COUNT; i++) {
        g_op op = (g_op)i;
        unsigned f = g_op_flags(op);
        g_opkind k = g_op_kind(op);
        g_sig sig = g_op_sig(op);
        g_subk sk = g_op_subk(op);

        RULE(op, name_chars_ok(g_op_name(op)));
        RULE(op, sig < G_SIG_COUNT);
        RULE(op, !(f & G_OPF_PURE) || !(f & (G_OPF_STATE | G_OPF_TRAPS | G_OPF_MEM)));
        RULE(op, !(f & G_OPF_TRAPS) || (f & G_OPF_STATE));
        RULE(op, !(f & G_OPF_MEM) || (f & G_OPF_STATE));
        RULE(op, !(f & G_OPF_NT) || (f & G_OPF_TRAPS));
        /* An ordinary node is either pure or ordered by the state token. Regions carry the
         * token as an ordinary value, so they set neither. */
        RULE(op, k != G_OPK_PLAIN || (f & (G_OPF_PURE | G_OPF_STATE)) || sig == G_SIG_FACT || sig == G_SIG_READABLE);
        RULE(op, k != G_OPK_REGION || f == 0);
        RULE(op, k != G_OPK_TERM || !(f & G_OPF_PURE));

        bool region_sig = sig == G_SIG_IF || sig == G_SIG_SWITCH || sig == G_SIG_LOOP ||
                          sig == G_SIG_BLOCK;
        bool term_sig = sig == G_SIG_VALS || sig == G_SIG_TRAP || sig == G_SIG_TAILCALL;
        RULE(op, region_sig == (k == G_OPK_REGION));
        RULE(op, term_sig == (k == G_OPK_TERM));
        RULE(op, (sig == G_SIG_ICMP || sig == G_SIG_LICMP) == (sk == G_SUBK_ICMP));
        RULE(op, (sig == G_SIG_FCMP || sig == G_SIG_LFCMP) == (sk == G_SUBK_FCMP));
        RULE(op, (sig == G_SIG_ARMW) == (sk == G_SUBK_RMW));
        RULE(op, sk != G_SUBK_ORDER || (f & G_OPF_MEM));

        g_shape s = g_op_shape(op, false);
        RULE(op, s.ok);
        RULE(op, s.state == ((f & G_OPF_STATE) != 0));
        RULE(op, s.nargs >= -1 && s.nres >= -1);
        RULE(op, k != G_OPK_TERM || s.nres == 0);

        g_shape nt = g_op_shape(op, true);
        RULE(op, nt.ok == ((f & G_OPF_NT) != 0));
        if (nt.ok) {
            RULE(op, !nt.state);
            RULE(op, nt.nargs == s.nargs && nt.nres == s.nres);
            RULE(op, g_op_is_pure(op, true));
        }
        RULE(op, g_op_is_pure(op, false) == ((f & G_OPF_PURE) != 0));
    }
}

static void test_names(void) {
    for (unsigned i = 0; i < G_OP_COUNT; i++) {
        const char *n = g_op_name((g_op)i);
        g_op back = G_OP_COUNT;
        CHECK(g_op_by_name(n, strlen(n), &back) == G_OK);
        CHECK(back == (g_op)i);
        for (unsigned j = i + 1; j < G_OP_COUNT; j++) CHECK(strcmp(n, g_op_name((g_op)j)) != 0);
    }
    g_op op = G_ADD;
    CHECK(g_op_by_name("nope", 4, &op) == G_ERR_INVALID_ARG);
    CHECK(op == G_ADD); /* untouched on failure */
    CHECK(g_op_by_name("div.s.i32", 5, &op) == G_OK && op == G_DIV_S); /* length, not NUL */
    CHECK(g_op_by_name("div", 3, &op) == G_ERR_INVALID_ARG);
    CHECK(g_op_by_name(nullptr, 0, &op) == G_ERR_INVALID_ARG);
    CHECK(g_op_by_name("add", 3, nullptr) == G_ERR_INVALID_ARG);
    CHECK(strcmp(g_op_name(G_OP_COUNT), "?") == 0);
    CHECK(strcmp(g_op_name((g_op)-1), "?") == 0);
    CHECK(g_op_sig(G_OP_COUNT) == G_SIG_COUNT);
    CHECK(g_op_flags(G_OP_COUNT) == 0);
    CHECK(!g_op_shape(G_OP_COUNT, false).ok);
}

/* Spot checks of the design: what traps, what is pure, what takes state. */
static void test_semantics(void) {
    CHECK(g_op_flags(G_ADD) == G_OPF_PURE);
    CHECK(g_op_is_pure(G_DIV_S, false) == false);
    CHECK(g_op_is_pure(G_DIV_S, true) == true);
    CHECK(g_op_is_pure(G_ADD, true) == true); /* pure either way; .nt itself is refused */
    CHECK(!g_op_shape(G_ADD, true).ok);
    CHECK(g_op_flags(G_FCVT_S) & G_OPF_TRAPS);
    CHECK(!(g_op_flags(G_ITOF_S) & G_OPF_TRAPS));
    CHECK(g_op_flags(G_LOAD) & G_OPF_STATE);
    CHECK(!(g_op_flags(G_LOAD) & G_OPF_TRAPS)); /* a valid address is a precondition */
    CHECK(g_op_flags(G_SLOT) & G_OPF_MEM);      /* created zero-filled: it writes */
    CHECK(g_op_flags(G_CALL) & G_OPF_TRAPS);
    CHECK(g_op_kind(G_LOOP) == G_OPK_REGION);
    CHECK(g_op_kind(G_EXIT) == G_OPK_TERM);

    g_shape s = g_op_shape(G_DIV_U, false);
    CHECK(s.ok && s.state && s.nargs == 2 && s.nres == 1);
    s = g_op_shape(G_ADDO_U, false);
    CHECK(s.ok && !s.state && s.nargs == 2 && s.nres == 2);
    s = g_op_shape(G_ACAS, false);
    CHECK(s.ok && s.state && s.nargs == 3 && s.nres == 2);
    s = g_op_shape(G_TRAP, false);
    CHECK(s.ok && s.state && s.nargs == 0 && s.nres == 0);
    s = g_op_shape(G_CALL, false);
    CHECK(s.ok && s.state && s.nargs == -1 && s.nres == -1);
    s = g_op_shape(G_IF, false);
    CHECK(s.ok && !s.state && s.nargs == 1 && s.nres == -1);
}

static void test_subs(void) {
    struct { g_subk k; unsigned count; } t[] = {
        {G_SUBK_ICMP, G_ICMP_COUNT}, {G_SUBK_FCMP, G_FCMP_COUNT},
        {G_SUBK_ORDER, G_ORDER_COUNT}, {G_SUBK_RMW, G_RMW_COUNT},
    };
    for (unsigned j = 0; j < sizeof t / sizeof t[0]; j++) {
        for (unsigned i = 0; i < t[j].count; i++) {
            const char *n = g_sub_name(t[j].k, i);
            unsigned back = 999;
            CHECK(name_chars_ok(n));
            CHECK(g_sub_by_name(t[j].k, n, strlen(n), &back) == G_OK && back == i);
            for (unsigned m = i + 1; m < t[j].count; m++) CHECK(strcmp(n, g_sub_name(t[j].k, m)) != 0);
        }
        CHECK(strcmp(g_sub_name(t[j].k, t[j].count), "?") == 0 || t[j].k == G_SUBK_RMW);
    }
    unsigned v = 7;
    CHECK(strcmp(g_sub_name(G_SUBK_NONE, 0), "") == 0);
    CHECK(g_sub_by_name(G_SUBK_NONE, "eq", 2, &v) == G_ERR_INVALID_ARG && v == 7);
    CHECK(g_sub_by_name(G_SUBK_ICMP, "oeq", 3, &v) == G_ERR_INVALID_ARG);
    CHECK(g_sub_by_name(G_SUBK_FCMP, "oeq", 3, &v) == G_OK && v == G_FCMP_OEQ);
    CHECK(g_sub_by_name(G_SUBK_ICMP, nullptr, 0, &v) == G_ERR_INVALID_ARG);

    for (unsigned r = 0; r < G_RMW_COUNT; r++) {
        for (unsigned o = 0; o < G_ORDER_COUNT; o++) {
            uint8_t sub = g_rmw_sub((g_rmw)r, (g_order)o);
            CHECK(g_rmw_sub_op(sub) == (g_rmw)r && g_rmw_sub_order(sub) == (g_order)o);
            CHECK(strcmp(g_sub_name(G_SUBK_RMW, sub), g_sub_name(G_SUBK_RMW, r)) == 0);
        }
    }
}

/* ---- the text form columns -------------------------------------------------------------- */

static bool in_list(const char *item, size_t len, const char *const *words) {
    for (; *words; words++) if (g_form_is(item, len, *words)) return true;
    return false;
}

/* One form: every item is known, the value operands and results agree with the shape, and a
 * variable count in the shape is a variable item in the form (and the reverse). */
static void check_form(g_op op, g_form f, g_shape s, bool term) {
    static const char *const operand_words[] = {"v", "lit", "sym", "call", "icall", "inits", "depth", "v*", nullptr};
    static const char *const result_words[] = {"T", "=0", "=1", "=2", "i1", "ptr", "f32", "f64", "T*", nullptr};
    static const char *const attr_kinds[] = {"u8", "u32", "u64", "trap", "lit0", nullptr};
    const char *l, *it;
    size_t n;
    int nv = 0, nlit = 0;
    bool var_args = false;
    l = f.operands;
    while (g_form_next(&l, &it, &n)) {
        RULE(op, in_list(it, n, operand_words));
        if (g_form_is(it, n, "v") || g_form_is(it, n, "icall")) nv++;
        if (g_form_is(it, n, "lit")) nlit++;
        if (g_form_is(it, n, "call") || g_form_is(it, n, "icall") || g_form_is(it, n, "inits") || g_form_is(it, n, "v*"))
            var_args = true;
    }
    RULE(op, nlit == 0 || g_op_sig(op) == G_SIG_CONST);
    RULE(op, var_args == (s.nargs < 0));
    RULE(op, var_args || nv == s.nargs);

    int nr = 0;
    bool var_res = false;
    l = f.results;
    while (g_form_next(&l, &it, &n)) {
        RULE(op, in_list(it, n, result_words));
        if (it[0] == '=') RULE(op, it[1] - '0' < nv);
        if (g_form_is(it, n, "T*")) var_res = true;
        nr++;
    }
    RULE(op, var_res == (s.nres < 0 && !term));
    RULE(op, var_res || nr == (term ? 0 : s.nres));

    l = f.attrs;
    while (g_form_next(&l, &it, &n)) {
        size_t colon = 0;
        while (colon < n && it[colon] != ':') colon++;
        RULE(op, colon > 0 && it[0] >= 'a' && it[0] <= 'z');
        if (colon < n) {
            size_t kn = n - colon - 1;
            if (kn > 0 && it[n - 1] == '!') kn--;
            RULE(op, in_list(it + colon + 1, kn, attr_kinds));
        }
    }
}

static void test_forms(void) {
    for (unsigned i = 0; i < G_OP_COUNT; i++) {
        g_op op = (g_op)i;
        check_form(op, g_op_form(op), g_op_shape(op, false), g_op_kind(op) == G_OPK_TERM);
        /* regions and calls have variable results; nothing else does */
        bool calls = g_op_sig(op) == G_SIG_CALL || g_op_sig(op) == G_SIG_CALLI || g_op_sig(op) == G_SIG_TAILCALL;
        RULE(op, (g_op_kind(op) == G_OPK_REGION || calls) == (strstr(g_op_form(op).results, "T*") != nullptr ||
                                                              (calls && g_op_kind(op) == G_OPK_TERM)));
    }
    /* yield is exit at depth 0: the form of exit without the depth */
    g_form y = g_op_form(G_OP_COUNT);
    CHECK(strcmp(y.operands, "v*") == 0 && y.attrs[0] == '\0' && y.results[0] == '\0');
    CHECK(strcmp(g_op_form(G_EXIT).operands, "depth,v*") == 0);
    /* "-" is the empty list; an out-of-range operation has no form */
    CHECK(g_op_form(G_ADD).attrs[0] == '\0');
    CHECK(g_op_form((g_op)(G_OP_COUNT + 1)).operands[0] == '\0');
    const char *l = "a,bc", *it;
    size_t n;
    CHECK(g_form_next(&l, &it, &n) && n == 1 && g_form_is(it, n, "a"));
    CHECK(g_form_next(&l, &it, &n) && n == 2 && g_form_is(it, n, "bc") && !g_form_is(it, n, "b"));
    CHECK(!g_form_next(&l, &it, &n));
}

int main(void) {
    test_rules();
    test_forms();
    test_names();
    test_semantics();
    test_subs();
    printf("ops_test: %d checks, %d failures, %d operations\n", checks, failures, (int)G_OP_COUNT);
    return failures != 0;
}
