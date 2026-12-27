/* mini.c - a small language for testing lowend from a front end that is not Lowent.
 *
 *   mini FILE.mini OUT.gir
 *
 * reads the program, builds its G-IR through the builder of src/g_ir.h, verifies it and
 * writes it as .gir text. Errors go to stderr as "FILE:LINE: reason" (exit 1).
 *
 * The language: integers (64-bit, wrapping), arrays of them, functions and loops.
 *
 *   program := ("fn" NAME "(" [param {"," param}] ")" block)*
 *   param   := NAME ["[" "]"]                      an array parameter, passed by reference
 *   block   := "{" stmt* "}"
 *   stmt    := "var" NAME ["=" expr] ";"           a variable, 0 unless given
 *            | "var" NAME "[" NUMBER "]" ";"       an array of zeros (in a function's own block)
 *            | NAME "=" expr ";" | NAME "[" expr "]" "=" expr ";"
 *            | "if" expr block ["else" (block | if-stmt)]
 *            | "while" expr block | "break" ";" | "continue" ";"
 *            | "return" expr ";" | expr ";"
 *   expr    := binary operators, loosest first: || ; && ; | ; ^ ; & ; == != ; < <= > >= ;
 *              + - ; * / % ; then unary - and !, a NUMBER (decimal or 0x), NAME, NAME[expr],
 *              NAME(args), len(NAME), (expr). || and && stop early and give 0 or 1, as do
 *              comparisons and !. / and % round toward zero and trap on zero and MIN / -1.
 *   comment := "#" to the end of the line
 *
 * A variable belongs to its function, from its declaration on; a name is declared once per
 * function. A function without a return gives 0. Indexing outside an array traps with code 1
 * ("index out of range", exit 9) at the statement's line.
 *
 * Every variable lives in a stack slot made on entry, so loops and branches thread only the
 * state token; the code is plain on purpose: it tests lowering, not this front end.
 */
#include "g_ir.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAXV = 256, MAXF = 128, MAXP = 16, MAXLOOP = 64 };
enum { T_END, T_NUM, T_NAME, T_PUNCT };
typedef struct { int k, n, line; const char *s; uint64_t v; } tok;
typedef struct { const char *s; int n, arr, declared; uint64_t size; g_val p, len; } var;
typedef struct { const char *s; int n, np, arr[MAXP], body; g_sym sym; } fn;

static struct {
    const char *file;
    tok *t; int nt, at;
    g_mod m; g_b b; g_val st; int depth; g_trap bounds;
    struct { int body, inner; } loop[MAXLOOP]; int nloop;
    var v[MAXV]; int nv;
    fn f[MAXF]; int nf;
} C;

[[noreturn]] static void die(int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s:%d: ", C.file, line);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}
#define CK(x) do { if ((x) != G_OK) die(cur()->line, "G-IR refused %s", #x); } while (0)

/* ---- words ---------------------------------------------------------------------------- */

static void lex(const char *p) {
    int line = 1, cap = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == '#') {
            if (*p == '#') { while (*p && *p != '\n') p++; continue; }
            if (*p++ == '\n') line++;
        }
        if (C.nt == cap && !(C.t = realloc(C.t, (size_t)(cap = cap ? 2 * cap : 256) * sizeof *C.t)))
            die(line, "out of memory");
        tok *t = &C.t[C.nt++];
        *t = (tok){.k = T_END, .s = p, .line = line};
        if (!*p) return;
        if (isdigit((unsigned char)*p)) {
            int hex = p[0] == '0' && (p[1] == 'x' || p[1] == 'X'), base = hex ? 16 : 10, any = 0;
            const char *q = p + (hex ? 2 : 0);
            for (;; q++, any = 1) {
                int d = isdigit((unsigned char)*q) ? *q - '0'
                      : hex && isxdigit((unsigned char)*q) ? tolower((unsigned char)*q) - 'a' + 10 : -1;
                if (d < 0) break;
                if (t->v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) die(line, "number too large");
                t->v = t->v * (uint64_t)base + (uint64_t)d;
            }
            if (!any || isalnum((unsigned char)*q) || *q == '_') die(line, "bad number");
            if (!hex && t->v > (uint64_t)INT64_MAX + 1) die(line, "number too large");
            t->k = T_NUM, t->n = (int)(q - p), p = q;
        } else if (isalpha((unsigned char)*p) || *p == '_') {
            const char *q = p;
            while (isalnum((unsigned char)*q) || *q == '_') q++;
            t->k = T_NAME, t->n = (int)(q - p), p = q;
        } else {
            static const char *two[] = {"==", "!=", "<=", ">=", "&&", "||"};
            t->k = T_PUNCT, t->n = 1;
            for (int i = 0; i < 6; i++) if (!strncmp(p, two[i], 2)) t->n = 2;
            if (t->n == 1 && !strchr("(){}[],;=<>+-*/%&|^!", *p)) die(line, "unexpected '%c'", *p);
            p += t->n;
        }
    }
}

static tok *cur(void) { return &C.t[C.at]; }
static int is(const char *w) {
    tok *t = cur();
    return t->k != T_END && t->k != T_NUM && (int)strlen(w) == t->n && !strncmp(t->s, w, (size_t)t->n);
}
static int eat(const char *w) { return is(w) ? (C.at++, 1) : 0; }
static void want(const char *w) { if (!eat(w)) die(cur()->line, "expected '%s'", w); }
static tok *name(void) {
    static const char *kw[] = {"fn", "var", "if", "else", "while", "break", "continue", "return", "len"};
    tok *t = cur();
    if (t->k != T_NAME) die(t->line, "expected a name");
    for (int i = 0; i < 9; i++) if (is(kw[i])) die(t->line, "'%s' is a keyword", kw[i]);
    C.at++;
    return t;
}
static int same(const tok *t, const char *s, int n) { return t->n == n && !strncmp(t->s, s, (size_t)n); }

/* ---- values --------------------------------------------------------------------------- */

static const g_ty ST = G_TY_ST, I64 = G_TY_I64;
static g_val num(uint64_t v) { g_val r; CK(g_b_iconst(&C.b, I64, v, 0, &r)); return r; }
static g_val pure(g_op op, g_val x, g_val y) { g_val r, a[2] = {x, y}; CK(g_b_pure(&C.b, op, a, 2, &r)); return r; }
static g_val cmp(g_icmp p, g_val x, g_val y) { g_val r; CK(g_b_icmp(&C.b, p, x, y, &r)); return r; }
static g_val wide(g_val c) { g_val r; CK(g_b_conv(&C.b, G_ZEXT, c, I64, &r)); return r; }
static g_val res(g_node n, uint32_t k) { return g_node_result(&C.m, n, k); }
static void yield(const g_val *v, uint32_t n) { CK(g_b_exit(&C.b, 0, v, n)); }

static var *find(const tok *t) {
    for (int i = 0; i < C.nv; i++)
        if (same(t, C.v[i].s, C.v[i].n)) {
            if (!C.v[i].declared) die(t->line, "'%.*s' used before its declaration", t->n, t->s);
            return &C.v[i];
        }
    die(t->line, "no variable '%.*s'", t->n, t->s);
}
static var *scalar(const tok *t) { var *v = find(t); if (v->arr) die(t->line, "'%.*s' is an array", t->n, t->s); return v; }
static var *array(const tok *t) { var *v = find(t); if (!v->arr) die(t->line, "'%.*s' is not an array", t->n, t->s); return v; }

static g_val load(g_val p) { g_val v, st; CK(g_b_load(&C.b, I64, p, 8, C.st, &v, &st)); C.st = st; return v; }
static void store(g_val p, g_val v) { g_val st; CK(g_b_store(&C.b, p, v, 8, C.st, &st)); C.st = st; }
static g_val element(var *a, g_val i) { /* checks the index, gives the element's address */
    g_val st, p;
    CK(g_b_trapif(&C.b, cmp(G_ICMP_UGE, i, a->len), C.bounds, C.st, &st));
    C.st = st;
    g_val at[2] = {a->p, pure(G_MUL, i, num(8))};
    CK(g_b_pure(&C.b, G_PTRADD, at, 2, &p));
    return p;
}

/* ---- expressions ---------------------------------------------------------------------- */

static g_val expr(void);
static g_val expr_at(int l);
static g_val truth(g_val x) { return cmp(G_ICMP_NE, x, num(0)); }

static g_val call(const tok *t) {
    fn *f = nullptr;
    for (int i = 0; i < C.nf; i++) if (same(t, C.f[i].s, C.f[i].n)) f = &C.f[i];
    if (!f) die(t->line, "no function '%.*s'", t->n, t->s);
    g_val a[2 * MAXP + 1];
    uint32_t n = 0;
    for (int k = 0; k < f->np; k++) {
        if (k) want(",");
        if (f->arr[k]) { var *v = array(name()); a[n++] = v->p; a[n++] = v->len; }
        else a[n++] = expr();
    }
    if (is(",")) die(cur()->line, "'%.*s' takes %d arguments", t->n, t->s, f->np);
    want(")");
    a[n++] = C.st;
    g_node nd;
    CK(g_b_call(&C.b, f->sym, a, n, &nd));
    C.st = res(nd, 1);
    return res(nd, 0);
}

static g_val primary(void) {
    tok *t = cur();
    if (eat("-")) return pure(G_SUB, num(0), primary());
    if (eat("!")) return wide(cmp(G_ICMP_EQ, primary(), num(0)));
    if (eat("(")) { g_val v = expr(); want(")"); return v; }
    if (t->k == T_NUM) { C.at++; return num(t->v); }
    if (eat("len")) { want("("); var *a = array(name()); want(")"); return a->len; }
    t = name();
    if (eat("(")) return call(t);
    if (eat("[")) { var *a = array(t); g_val i = expr(); want("]"); return load(element(a, i)); }
    return load(scalar(t)->p);
}

/* x && y, x || y: y runs only when x does not decide; and is 1 for &&, 0 for || */
static g_val early(g_val x, int and) {
    g_node nd;
    g_region r[2], at = C.b.at;
    g_ty rt[2] = {I64, ST};
    g_val st = C.st;
    CK(g_b_if(&C.b, truth(x), rt, 2, &nd, &r[0], &r[1]));
    C.depth++;
    for (int k = 0; k < 2; k++) { /* y in the then arm of &&, the else arm of || */
        g_b_at(&C.b, r[k]);
        C.st = st;
        g_val v[2];
        v[0] = k == !and ? wide(truth(expr_at(and + 1))) : num((uint64_t)!and);
        v[1] = C.st;
        yield(v, 2);
    }
    C.depth--;
    g_b_at(&C.b, at);
    C.st = res(nd, 1);
    return res(nd, 0);
}

static const char *ops[9][4] = {{"||"}, {"&&"}, {"|"}, {"^"}, {"&"}, {"==", "!="},
                                {"<", "<=", ">", ">="}, {"+", "-"}, {"*", "/", "%"}};
static g_val expr_at(int l) {
    if (l == 9) return primary();
    g_val x = expr_at(l + 1);
    for (;;) {
        const char *op = nullptr;
        for (int i = 0; i < 4 && ops[l][i]; i++) if (is(ops[l][i])) op = ops[l][i];
        if (!op) return x;
        C.at++;
        if (l < 2) { x = early(x, l); continue; }
        g_val y = expr_at(l + 1), st;
        switch (op[0] * 256 + op[1]) {
        case '|' * 256: x = pure(G_OR, x, y); break;
        case '^' * 256: x = pure(G_XOR, x, y); break;
        case '&' * 256: x = pure(G_AND, x, y); break;
        case '+' * 256: x = pure(G_ADD, x, y); break;
        case '-' * 256: x = pure(G_SUB, x, y); break;
        case '*' * 256: x = pure(G_MUL, x, y); break;
        case '/' * 256: CK(g_b_divst(&C.b, G_DIV_S, x, y, C.st, &x, &st)); C.st = st; break;
        case '%' * 256: CK(g_b_divst(&C.b, G_REM_S, x, y, C.st, &x, &st)); C.st = st; break;
        case '=' * 256 + '=': x = wide(cmp(G_ICMP_EQ, x, y)); break;
        case '!' * 256 + '=': x = wide(cmp(G_ICMP_NE, x, y)); break;
        case '<' * 256: x = wide(cmp(G_ICMP_SLT, x, y)); break;
        case '<' * 256 + '=': x = wide(cmp(G_ICMP_SLE, x, y)); break;
        case '>' * 256: x = wide(cmp(G_ICMP_SGT, x, y)); break;
        default: x = wide(cmp(G_ICMP_SGE, x, y)); break;
        }
    }
}
static g_val expr(void) { return expr_at(0); }

/* ---- statements: each says whether it ended its region -------------------------------- */

static int block(void);
static int stmt(void);

static void at_line(int line) {
    uint32_t loc;
    CK(g_mod_loc(&C.m, C.file, strlen(C.file), (uint32_t)line, &loc));
    g_b_set_loc(&C.b, loc);
}

static void if_stmt(void) {
    g_node nd;
    g_region r[2], at = C.b.at;
    g_val c = truth(expr()), st = C.st;
    CK(g_b_if(&C.b, c, &ST, 1, &nd, &r[0], &r[1]));
    C.depth++;
    for (int k = 0; k < 2; k++) {
        g_b_at(&C.b, r[k]);
        C.st = st;
        int done = 0;
        if (k == 0) done = block();
        else if (eat("else")) { if (is("if")) stmt(); else done = block(); }
        if (!done) yield(&C.st, 1);
    }
    C.depth--;
    g_b_at(&C.b, at);
    C.st = res(nd, 0);
}

/* loop (st) { if !cond { exit to the loop } ; st = block { body } ; next st } */
static void while_stmt(int line) {
    if (C.nloop == MAXLOOP) die(line, "loops nested too deep");
    g_node lp, ifn, blk;
    g_region body, r[2], inner, at = C.b.at;
    CK(g_b_loop(&C.b, &C.st, 1, &ST, 1, &lp, &body));
    g_b_at(&C.b, body);
    C.st = g_region_param(&C.m, body, 0);
    int d = ++C.depth;
    CK(g_b_if(&C.b, cmp(G_ICMP_EQ, expr(), num(0)), nullptr, 0, &ifn, &r[0], &r[1]));
    g_b_at(&C.b, r[0]);
    CK(g_b_exit(&C.b, 1, &C.st, 1));
    g_b_at(&C.b, r[1]);
    yield(nullptr, 0);
    g_b_at(&C.b, body);
    CK(g_b_block(&C.b, &ST, 1, &blk, &inner));
    g_b_at(&C.b, inner);
    C.depth++;
    C.loop[C.nloop].body = d, C.loop[C.nloop++].inner = d + 1;
    if (!block()) yield(&C.st, 1);
    C.nloop--;
    C.depth -= 2;
    g_b_at(&C.b, body);
    C.st = res(blk, 0);
    CK(g_b_next(&C.b, &C.st, 1));
    g_b_at(&C.b, at);
    C.st = res(lp, 0);
}

static int stmt(void) {
    tok *t = cur();
    at_line(t->line);
    if (eat("{")) { C.at--; return block(); }
    if (eat("if")) { if_stmt(); return 0; }
    if (eat("while")) { while_stmt(t->line); return 0; }
    if (eat("break") || eat("continue")) {
        if (!C.nloop) die(t->line, "'%.*s' outside a loop", t->n, t->s);
        int to = t->n == 5 ? C.loop[C.nloop - 1].body : C.loop[C.nloop - 1].inner;
        want(";");
        CK(g_b_exit(&C.b, (uint32_t)(C.depth - to), &C.st, 1));
        return 1;
    }
    if (eat("return")) {
        g_val v[2] = {expr(), C.st};
        want(";");
        CK(g_b_return(&C.b, v, 2));
        return 1;
    }
    if (eat("var")) {
        tok *n = name();
        var *v = nullptr;
        for (int i = 0; i < C.nv; i++) if (same(n, C.v[i].s, C.v[i].n)) v = &C.v[i];
        v->declared = 1;
        if (v->arr) {
            if (C.depth) die(t->line, "an array is declared in its function's own block");
            want("["); C.at++; want("]");
        } else store(v->p, eat("=") ? expr() : num(0));
        want(";");
        return 0;
    }
    if (t->k == T_NAME && (C.t[C.at + 1].s[0] == '=' && C.t[C.at + 1].n == 1)) {
        var *v = scalar(name());
        want("=");
        store(v->p, expr());
    } else if (t->k == T_NAME && C.t[C.at + 1].s[0] == '[') {
        var *a = array(name());
        want("[");
        g_val p = element(a, expr());
        want("]");
        want("=");
        store(p, expr());
    } else expr();
    want(";");
    return 0;
}

static int block(void) {
    want("{");
    int done = 0;
    while (!eat("}")) {
        if (cur()->k == T_END) die(cur()->line, "expected '}'");
        if (done) die(cur()->line, "this statement is never reached");
        done = stmt();
    }
    return done;
}

/* ---- functions ------------------------------------------------------------------------ */

static void declare(void) {
    while (cur()->k != T_END) {
        if (!eat("fn")) die(cur()->line, "expected 'fn'");
        if (C.nf == MAXF) die(cur()->line, "too many functions");
        fn *f = &C.f[C.nf];
        tok *n = name();
        for (int i = 0; i < C.nf; i++) if (same(n, C.f[i].s, C.f[i].n)) die(n->line, "a second function '%.*s'", n->n, n->s);
        *f = (fn){.s = n->s, .n = n->n};
        want("(");
        g_ty pt[2 * MAXP + 1], rt[2] = {I64, ST};
        uint32_t np = 0;
        while (!eat(")")) {
            if (f->np && !eat(",")) die(cur()->line, "expected ',' or ')'");
            if (f->np == MAXP) die(cur()->line, "more than %d parameters", MAXP);
            name();
            f->arr[f->np] = eat("[") ? (want("]"), 1) : 0;
            if (f->arr[f->np++]) pt[np++] = G_TY_PTR;
            pt[np++] = I64;
        }
        pt[np++] = ST;
        g_ftype ft;
        g_region body;
        CK(g_mod_ftype(&C.m, pt, np, rt, 2, &ft));
        CK(g_mod_func(&C.m, n->s, (size_t)n->n, ft, &f->sym, &body));
        f->body = C.at;
        C.nf++;
        if (!is("{")) die(cur()->line, "expected '{'");
        for (int depth = 0; depth += is("{") - is("}"), C.at++, depth;)
            if (cur()->k == T_END) die(cur()->line, "expected '}'");
    }
}

static void add_var(tok *n, int arr) {
    for (int i = 0; i < C.nv; i++) if (same(n, C.v[i].s, C.v[i].n)) die(n->line, "a second '%.*s' in this function", n->n, n->s);
    if (C.nv == MAXV) die(n->line, "too many variables");
    C.v[C.nv++] = (var){.s = n->s, .n = n->n, .arr = arr};
}

static void define(fn *f) {
    g_syminfo *si = g_mod_sym(&C.m, f->sym);
    g_region body = {si->body};
    g_b_init(&C.b, &C.m, body);
    C.nv = 0, C.depth = 0, C.nloop = 0;
    /* the parameters, then every variable of the body, each in its own slot */
    int at = C.at = f->body;
    while (!is("(")) C.at--;
    C.at++;
    for (int k = 0; k < f->np; k++, eat(",")) { add_var(name(), f->arr[k]); if (f->arr[k]) C.at += 2; }
    C.at = at;
    for (int depth = 0; depth += is("{") - is("}"), C.at++, depth;)
        if (is("var")) {
            C.at++;
            tok *n = name();
            add_var(n, is("["));
            if (is("[")) {
                if (C.t[C.at + 1].k != T_NUM || C.t[C.at + 1].v == 0 || C.t[C.at + 1].v > 1u << 20)
                    die(cur()->line, "an array has 1 to 1048576 elements");
                C.v[C.nv - 1].size = C.t[C.at + 1].v;
            }
            C.at--;
        }
    C.at = at;
    at_line(cur()->line);
    C.st = g_region_param(&C.m, body, 0);
    for (int k = 0, a = 0; k < f->np; k++) /* find the state token: after every parameter */
        a += f->arr[k] ? 2 : 1, C.st = g_region_param(&C.m, body, (uint32_t)a);
    uint32_t a = 0;
    for (int i = 0; i < C.nv; i++) {
        var *v = &C.v[i];
        g_val p, st;
        if (i < f->np) v->declared = 1;
        if (i < f->np && v->arr) { v->p = g_region_param(&C.m, body, a++); v->len = g_region_param(&C.m, body, a++); continue; }
        CK(g_b_slot(&C.b, v->arr ? v->size * 8 : 8, 8, C.st, &p, &st));
        C.st = st, v->p = p;
        if (v->arr) v->len = num(v->size);
        if (i < f->np) store(p, g_region_param(&C.m, body, a++));
    }
    if (!block()) { g_val r[2] = {num(0), C.st}; CK(g_b_return(&C.b, r, 2)); }
}

int main(int argc, char **argv) {
    if (argc != 3) { fputs("usage: mini FILE.mini OUT.gir\n", stderr); return 2; }
    const char *slash = strrchr(argv[1], '/');
    C.file = slash ? slash + 1 : argv[1];
    FILE *in = fopen(argv[1], "rb");
    if (!in) { perror(argv[1]); return 2; }
    static char text[1 << 20];
    size_t n = fread(text, 1, sizeof text - 1, in);
    int big = !feof(in);
    fclose(in);
    if (big || memchr(text, 0, n)) { fprintf(stderr, "%s: too large or not text\n", argv[1]); return 2; }
    lex(text);
    if (g_mod_init(&C.m, 64) != G_OK) return 2;
    CK(g_mod_trap(&C.m, 1, "index out of range", 18, 9, &C.bounds));
    declare();
    for (int i = 0; i < C.nf; i++) define(&C.f[i]);
    g_filesink err;
    g_filesink_init(&err, stderr);
    g_vrule first;
    if (g_verify(&C.m, &err.sink, &first) != G_OK) die(0, "the module it built does not verify");
    FILE *out = fopen(argv[2], "wb");
    if (!out) { perror(argv[2]); return 2; }
    g_filesink fs;
    g_filesink_init(&fs, out);
    int bad = g_print_mod(&C.m, &fs.sink) != G_OK;
    bad |= fclose(out) != 0;
    g_mod_free(&C.m);
    free(C.t);
    return bad ? 2 : 0;
}
