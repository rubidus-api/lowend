/* Tests for the random module generator.
 *
 *   gen_test [count]   builds `count` modules (default 2000; LOWEND_GEN_COUNT overrides) from
 *                      seeds 1, 2, ...; each must pass the verifier, print and read back to
 *                      the same text, come out the same from the same seed, and run every
 *                      function with random arguments to a return or a trap, never past the
 *                      memory precondition, a false .nt proof, the step limit or a call
 *                      outside the module. Over the whole run every operation the generator
 *                      makes must appear, `.nt` forms and 32-bit pointers among them.
 *                      The texts of seeds 1 .. 200 must hash to GEN_DIGEST, so every compiler
 *                      gives the same modules.
 *   gen_test --print <seed>   prints the module of one seed.
 *   gen_test --digest         prints the hash of the texts of seeds 1 .. 200.
 */
#include "g_gen.h"
#include "g_run.h"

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

static uint64_t rng(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* The module's text in a memsink of arena a; false when printing failed. */
static bool text_of(const g_mod *m, g_arena *a, g_memsink *ms) {
    g_memsink_init(ms, a);
    return g_print_mod(m, &ms->sink) == G_OK && g_sink_err(&ms->sink) == G_OK;
}

/* FNV-1a over the canonical texts of seeds 1 .. 200: the same on every compiler and machine.
 * When the generator changes on purpose, run `gen_test --digest` and put the new value here. */
#define GEN_DIGEST 0xb712d6fee74479eaull

static uint64_t digest(void) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t seed = 1; seed <= 200; seed++) {
        g_mod m;
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink t;
        if (g_gen_mod(&m, seed, nullptr, nullptr) == G_OK && text_of(&m, &a, &t))
            for (size_t k = 0; k < t.len; k++) h = (h ^ (unsigned char)t.data[k]) * 0x100000001b3ull;
        else
            h = 0;
        g_arena_free(&a);
        g_mod_free(&m);
    }
    return h;
}

static void show(const char *why, uint64_t seed, const g_mod *m) {
    fprintf(stderr, "gen_test: seed %llu: %s\n", (unsigned long long)seed, why);
    g_filesink fs;
    g_filesink_init(&fs, stderr);
    (void)g_verify(m, &fs.sink, nullptr);
    (void)g_print_mod(m, &fs.sink);
}

static int print_one(uint64_t seed, bool lanes) {
    g_mod m;
    g_err e = g_gen_mod(&m, seed, &(g_gen_opts){.lanes = lanes}, nullptr);
    g_filesink fs;
    g_filesink_init(&fs, stdout);
    if (e == G_OK) e = g_print_mod(&m, &fs.sink);
    g_mod_free(&m);
    return e == G_OK ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--print") == 0) return print_one(strtoull(argv[2], nullptr, 10), false);
    if (argc == 3 && strcmp(argv[1], "--print-lanes") == 0) return print_one(strtoull(argv[2], nullptr, 10), true);
    if (argc == 2 && strcmp(argv[1], "--digest") == 0) {
        printf("0x%016llx\n", (unsigned long long)digest());
        return 0;
    }
    unsigned count = 2000;
    const char *env = getenv("LOWEND_GEN_COUNT");
    if (argc == 2) count = (unsigned)strtoul(argv[1], nullptr, 10);
    else if (env && *env) count = (unsigned)strtoul(env, nullptr, 10);

    g_gen_stats total = {0};
    unsigned ends[G_RUN_END_COUNT] = {0}, mods32 = 0, shown = 0, trap_at[G_OP_COUNT] = {0};
    uint64_t runs = 0, steps = 0, max_steps = 0, funcs = 0;
    uint64_t arg_seed = 42;
    for (unsigned it = 0; it < count; it++) {
        uint64_t seed = it + 1;
        g_mod m;
        g_gen_stats st;
        const g_gen_opts o = {.lanes = it % 4 == 3}; /* a quarter of them with lanes */
        g_err e = g_gen_mod(&m, seed, &o, &st);
        CHECK(e == G_OK);
        if (e != G_OK) {
            g_mod_free(&m);
            continue;
        }
        for (unsigned k = 0; k < G_OP_COUNT; k++) total.ops[k] += st.ops[k];
        total.nt += st.nt;
        mods32 += m.ptr_bits == 32;

        g_err v = g_verify(&m, nullptr, nullptr);
        CHECK(v == G_OK);
        if (v != G_OK && shown++ < 3) show("does not verify", seed, &m);

        /* the text reads back to itself, and the seed gives the same text again */
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink t1, t2, t3;
        g_mod back, again;
        bool p1 = text_of(&m, &a, &t1);
        CHECK(p1);
        if (p1) {
            CHECK(g_parse_mod(&back, t1.data, t1.len, nullptr) == G_OK);
            CHECK(text_of(&back, &a, &t2) && t2.len == t1.len && memcmp(t1.data, t2.data, t1.len) == 0);
            g_mod_free(&back);
            CHECK(g_gen_mod(&again, seed, &o, nullptr) == G_OK);
            CHECK(text_of(&again, &a, &t3) && t3.len == t1.len && memcmp(t1.data, t3.data, t1.len) == 0);
            g_mod_free(&again);
        }
        g_arena_free(&a);

        g_runner r;
        if (v == G_OK && g_run_init(&r, &m) == G_OK) {
            for (uint32_t s = 0; s < m.syms.len; s++) {
                const g_syminfo *si = g_mod_sym(&m, (g_sym){s});
                if (si->kind != G_SK_FUNC) continue;
                funcs++;
                const g_ftypeinfo *ft = g_mod_ftypeinfo(&m, (g_ftype){si->ftype});
                g_word args[8] = {0}, res[8];
                for (uint32_t k = 0; k < ft->nparams; k++) {
                    unsigned b = g_ty_bits(g_mod_ftype_param(&m, ft, k), m.ptr_bits);
                    uint64_t lo = rng(&arg_seed) % 3 == 0 ? rng(&arg_seed) % 4 : rng(&arg_seed);
                    uint64_t hi = b > 64 ? rng(&arg_seed) : 0;
                    args[k] = (g_word){b >= 64 ? lo : b ? lo & ((1ull << b) - 1) : 0, hi};
                }
                g_run_out out;
                g_run_limits lim = {10000000, 0, 0};
                CHECK(g_run_call(&r, (g_sym){s}, args, ft->nparams, res, ft->nres, &lim, &out) == G_OK);
                runs++;
                ends[out.end < G_RUN_END_COUNT ? out.end : 0]++;
                steps += out.steps;
                if (out.steps > max_steps) max_steps = out.steps;
                if (out.end == G_RUN_TRAPPED) trap_at[g_mod_node(&m, (g_node){out.node})->op]++;
                bool ended = out.end == G_RUN_RETURNED || out.end == G_RUN_TRAPPED;
                CHECK(ended);
                if (!ended && shown++ < 3) {
                    fprintf(stderr, "gen_test: @%s ended: %s (%s) at node %u\n", si->name,
                            g_run_end_name(out.end), g_run_why_text(out.why), out.node);
                    show("a run did not end well", seed, &m);
                }
            }
            g_run_free(&r);
        }
        g_mod_free(&m);
    }

    uint64_t d = digest();
    CHECK(d == GEN_DIGEST);
    if (d != GEN_DIGEST) fprintf(stderr, "gen_test: the texts of seeds 1-200 hash to 0x%016llx\n", (unsigned long long)d);

    /* every operation the generator knows was made; it never makes calli or newctx, and swapctx only when
     * asked (pass_test does, and counts them) */
    unsigned missing = 0;
    for (unsigned k = 0; k < G_OP_COUNT; k++) {
        if (k == G_CALLI || k == G_NEWCTX || k == G_SWAPCTX || total.ops[k]) continue;
        if (count >= 500) {
            fprintf(stderr, "gen_test: no %s in %u modules\n", g_op_name((g_op)k), count);
            missing++;
        }
    }
    CHECK(missing == 0 || count < 500);
    CHECK(count < 500 || (total.nt > 0 && mods32 > 0 && ends[G_RUN_TRAPPED] > 0));

    printf("gen_test: %u modules (%u with 32-bit pointers), %llu functions, %llu runs: returned %u, trapped %u, "
           "other %llu; %llu steps, at most %llu in one run\n",
           count, mods32, (unsigned long long)funcs, (unsigned long long)runs, ends[G_RUN_RETURNED],
           ends[G_RUN_TRAPPED], (unsigned long long)(runs - ends[G_RUN_RETURNED] - ends[G_RUN_TRAPPED]),
           (unsigned long long)steps, (unsigned long long)max_steps);
    printf("gen_test: trapped at");
    for (unsigned k = 0; k < G_OP_COUNT; k++)
        if (trap_at[k]) printf(" %s %u", g_op_name((g_op)k), trap_at[k]);
    printf("\n");
    printf("gen_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
