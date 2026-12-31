/* asm_test.c - x86-64 assembly text of whole modules (l_asm), for tests/asm_test.sh.
 *
 *   asm_test [--update] OUTDIR FILE.gir... [--gen N]
 *
 * Each module (each FILE.gir, and with --gen N the generated modules of integers with seeds
 * 1..N) is lowered, allocated with the callee-saved registers first, framed and written,
 * twice from the start in this one process: the two texts must be equal byte for byte, and
 * hold nothing of the host. Writes OUTDIR/NAME.s, and the bytes the assembled object's .data
 * and .rodata must hold (OUTDIR/NAME.data, OUTDIR/NAME.rodata: the data symbols and the trap
 * records in order, each aligned with zero bytes). A FILE.gir with a tests/golden/NAME.s
 * beside it must write that text exactly (--update rewrites it). Also checks the block order
 * the writer uses, and the names and modules it refuses.
 */
#include "g_gen.h"
#include "l_asm.h"
#include "l_x64.h"
#include "t_x64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c)                                                                            \
    do {                                                                                    \
        checks++;                                                                           \
        if (!(c)) {                                                                         \
            failures++;                                                                     \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);           \
        }                                                                                   \
    } while (0)

static char *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return nullptr;
    size_t cap = 1 << 16, len = 0;
    char *s = malloc(cap);
    for (;;) {
        if (!s) {
            fclose(f);
            return nullptr;
        }
        len += fread(s + len, 1, cap - len, f);
        if (len < cap) break;
        cap *= 2;
        s = realloc(s, cap);
    }
    fclose(f);
    s[len] = '\0';
    *n = len;
    return s;
}

static bool write_file(const char *path, const void *p, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(p, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

/* Compiles g whole (l_compile: lowered, checked, allocated, framed) and writes its text
 * into t (an arena's memsink), every symbol exported; the reason when refused. */
static uint32_t flags; /* L_F_ISEL and L_F_LAYOUT with --isel */
static const char *compile(const g_mod *g, g_arena *a, g_memsink *t, m_mod *m) {
    if (m_mod_init(m, t_x64_target()) != G_OK) return "no module";
    const char *why = nullptr;
    uint32_t at = 0;
    if (l_compile(l_x64_backend(), g, m, nullptr, flags, a, &t->sink, &why, &at) != G_OK) return "compiling failed";
    return why;
}

/* The bytes .data (records false) or .rodata (true) must hold. */
static void section_bytes(const g_mod *g, const m_mod *m, bool records, const char *text, g_memsink *out) {
    if (!records) {
        for (uint32_t s = 0; s < g->syms.len; s++) {
            const g_syminfo *si = g_mod_sym(g, (g_sym){s});
            if (si->kind != G_SK_DATA) continue;
            while (out->len % si->align) g_putn(&out->sink, "", 1);
            g_putn(&out->sink, (const char *)si->bytes, si->nbytes);
        }
        return;
    }
    uint32_t *at = calloc((size_t)m->syms.len + 1, sizeof *at);
    if (!at) abort();
    for (uint32_t s = g->syms.len; s < m->syms.len; s++) {
        const m_sym *ms = m_mod_symbol(m, s);
        if (!ms->local) continue;
        char label[64];
        snprintf(label, sizeof label, "\n%.*s:\n", (int)ms->len, ms->name);
        if (!strstr(text, label)) continue; /* only the records a function refers to, and what they name */
        while (out->len % ms->align) g_putn(&out->sink, "", 1);
        at[s] = (uint32_t)out->len;
        uint32_t from = 0;
        for (uint32_t d = 0; d < ms->ndist; d++) {
            uint32_t far = at[ms->dist[d].to] - at[s];
            g_putn(&out->sink, (const char *)ms->bytes + from, ms->dist[d].at - from);
            for (unsigned k = 0; k < 4; k++) g_putn(&out->sink, (const char[]){(char)(far >> (8 * k))}, 1);
            from = ms->dist[d].at + 4;
        }
        g_putn(&out->sink, (const char *)ms->bytes + from, ms->nbytes - from);
    }
    free(at);
}

static unsigned modules, refused_modules, goldens;

static void one(const char *outdir, const char *name, const g_mod *g, const char *golden, bool update) {
    g_arena a1, a2;
    g_arena_init(&a1, 0);
    g_arena_init(&a2, 0);
    g_memsink t1, t2;
    g_memsink_init(&t1, &a1);
    g_memsink_init(&t2, &a2);
    m_mod m1, m2;
    const char *why1 = compile(g, &a1, &t1, &m1), *why2 = compile(g, &a2, &t2, &m2);
    CHECK((why1 == nullptr) == (why2 == nullptr));
    if (why1) {
        refused_modules++;
        if (golden || getenv("ASM_TEST_WHY")) {
            CHECK(!golden);
            fprintf(stderr, "asm_test: %s refused: %s\n", name, why1);
        }
    } else {
        modules++;
        CHECK(t1.len == t2.len && memcmp(t1.data, t2.data, t1.len) == 0); /* the same text, twice */
        g_put(&t1.sink, ""); /* t1.data as a string */
        g_putn(&t1.sink, "", 1);
        const char *text = t1.data;
        CHECK(!strstr(text, "/tmp") && !strstr(text, "/home")); /* nothing of the host */
        char path[512];
        snprintf(path, sizeof path, "%s/%s.s", outdir, name);
        CHECK(write_file(path, text, t1.len - 1));
        for (int r = 0; r < 2; r++) {
            g_arena ab;
            g_arena_init(&ab, 0);
            g_memsink b;
            g_memsink_init(&b, &ab);
            section_bytes(g, &m1, r, text, &b);
            snprintf(path, sizeof path, "%s/%s.%s", outdir, name, r ? "rodata" : "data");
            CHECK(write_file(path, b.data ? b.data : "", b.len));
            g_arena_free(&ab);
        }
        if (golden) {
            goldens++;
            if (update) {
                CHECK(write_file(golden, text, t1.len - 1));
            } else {
                size_t n = 0;
                char *want = read_file(golden, &n);
                bool same = want && n == t1.len - 1 && memcmp(want, text, n) == 0;
                CHECK(same);
                if (!same) fprintf(stderr, "asm_test: %s differs from %s (make golden-s rewrites it)\n", name, golden);
                free(want);
            }
        }
    }
    m_mod_free(&m1);
    m_mod_free(&m2);
    g_arena_free(&a1);
    g_arena_free(&a2);
}

/* The block order: a permutation, the entry first, no cold block before one that is not. */
static void test_block_order(void) {
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    uint32_t s = 0, b = 0;
    m_func *f = nullptr;
    CHECK(m_mod_sym(&m, "f", 1, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK);
    static const bool cold[] = {false, true, false, true, true, false, false};
    for (unsigned k = 1; k < sizeof cold / sizeof cold[0]; k++) CHECK(m_block_new(&m, f, &b) == G_OK);
    for (unsigned k = 0; k < sizeof cold / sizeof cold[0]; k++) m_func_block(f, k)->cold = cold[k];
    uint32_t order[8] = {0};
    l_block_order(f, order);
    static const uint32_t want[] = {0, 2, 5, 6, 1, 3, 4};
    CHECK(memcmp(order, want, sizeof want) == 0);
    m_mod_free(&m);
}

/* Names: the ones the two assemblers read alike are taken, the rest refused with the module. */
static void test_names(void) {
    static const struct {
        const char *name;
        bool ok;
    } names[] = {{"f", true}, {"a b", true}, {"$d", true}, {"\xed\x95\x9c", true}, {".x", true}, {"9a", true},
                 {".Lx", false}, {"a@b", false}, {"q\"x", false}, {"b\\s", false}, {"t\tb", false}, {"", false}};
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++)
        CHECK(t_sym_ok(names[k].name, (uint32_t)strlen(names[k].name)) == names[k].ok);
    static const char *const bad[] = {
        "gir 1 ptrbits=64\n\nfunc @.Lf($0) -> (st) {\n  return $0\n}\n",
        "gir 1 ptrbits=64\n\nfunc @memset($0) -> (st) {\n  return $0\n}\n",
        "gir 1 ptrbits=64\ndata @__lw_trap x\"00\" align=1\n",
        "gir 1 ptrbits=64\nstruct @Over { 0: i64 } size=32 align=32\n\nfunc @f(%0: ptr byval @Over) -> () export {\n  return\n}\n", /* not lowered */
    };
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        g_mod g;
        bool parsed = g_parse_mod(&g, bad[k], strlen(bad[k]), nullptr) == G_OK;
        CHECK(parsed);
        if (!parsed) {
            fprintf(stderr, "asm_test: case %zu does not parse\n", k);
            continue;
        }
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink t;
        g_memsink_init(&t, &a);
        m_mod m;
        CHECK(compile(&g, &a, &t, &m) != nullptr);
        m_mod_free(&m);
        g_arena_free(&a);
        g_mod_free(&g);
    }
}

int main(int argc, char **argv) {
    int i = 1;
    bool update = argc > 1 && strcmp(argv[1], "--update") == 0;
    if (update) i++;
    if (i < argc && strcmp(argv[i], "--isel") == 0) {
        flags = L_F_ISEL | L_F_LAYOUT;
        i++;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: asm_test [--update] [--isel] OUTDIR FILE.gir... [--gen N]\n");
        return 2;
    }
    const char *outdir = argv[i++];
    test_block_order();
    test_names();
    for (; i < argc; i++) {
        if (strcmp(argv[i], "--gen") == 0 && i + 1 < argc) {
            unsigned long n = strtoul(argv[++i], nullptr, 10);
            for (unsigned long seed = 1; seed <= n; seed++) {
                g_mod g;
                g_gen_opts o = {.ptr_bits = 64, .ints_only = 1, .max_params = seed % 3 == 0 ? 10 : 0};
                char name[64];
                snprintf(name, sizeof name, "gen_%lu", seed);
                if (g_gen_mod(&g, seed, &o, nullptr) == G_OK) one(outdir, name, &g, nullptr, false);
                else CHECK(false);
                g_mod_free(&g);
            }
            continue;
        }
        size_t n = 0;
        char *text = read_file(argv[i], &n);
        CHECK(text != nullptr);
        if (!text) continue;
        g_mod g;
        CHECK(g_parse_mod(&g, text, n, nullptr) == G_OK);
        const char *base = strrchr(argv[i], '/');
        base = base ? base + 1 : argv[i];
        char name[128], golden[512];
        snprintf(name, sizeof name, "%.*s", (int)(strlen(base) > 4 ? strlen(base) - 4 : strlen(base)), base);
        snprintf(golden, sizeof golden, "tests/golden/%s.s", name);
        FILE *gf = fopen(golden, "rb");
        bool has = gf != nullptr;
        if (gf) fclose(gf);
        one(outdir, name, &g, has || update ? golden : nullptr, update);
        g_mod_free(&g);
        free(text);
    }
    /* A 4-byte movl %r, %r MUST NOT be dropped as a no-op (it zeroes the upper 32 bits). */
    {
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        g_mod g;
        CHECK(g_mod_init(&g, 64) == G_OK);
        g_ftype ft;
        g_sym sy;
        g_region body;
        CHECK(g_mod_ftype(&g, (g_ty[]){G_TY_I32}, 1, (g_ty[]){G_TY_I64}, 1, &ft) == G_OK);
        CHECK(g_mod_func(&g, "z32", 3, ft, &sy, &body) == G_OK);
        uint32_t ms = 0;
        CHECK(m_mod_sym(&m, "z32", 3, M_SK_FUNC, &ms) == G_OK);
        m_func *f = nullptr;
        CHECK(m_func_new(&m, ms, &f) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 4, 0, (const m_opnd[]){m_preg(T_RAX, M_DEF), m_preg(T_RAX, M_USE)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(T_RAX, M_DEF), m_preg(T_RAX, M_USE)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_preg(T_RAX, M_USE)}, 1, M_NONE, nullptr) == G_OK);
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink out;
        g_memsink_init(&out, &a);
        m_func *arr[1] = {f};
        const char *why = nullptr;
        CHECK(l_asm(l_x64_backend(), &g, &m, arr, nullptr, nullptr, nullptr, 0, &a, &out.sink, &why) == G_OK && why == nullptr);
        g_putn(&out.sink, "", 1);
        CHECK(strstr(out.data, "\tmovl %eax, %eax\n") != nullptr);
        CHECK(strstr(out.data, "\tmovq %rax, %rax\n") == nullptr);
        g_arena_free(&a);
        g_mod_free(&g);
        m_mod_free(&m);
    }
    printf("asm_test: %u modules written twice alike (%u against a golden text), %u refused\n", modules, goldens, refused_modules);
    printf("asm_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
