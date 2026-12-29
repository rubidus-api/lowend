/* api_test.c - the public functions, seen as a client sees them: this file includes lowend.h and
 * no other header of lowend, is linked with liblowend.a alone, and is both C99 and C++.
 *
 *   api_test check|optimize|assemble LEVEL FILE   the text to stdout, the messages to stderr
 *   api_test self FILE...                         arguments, memory running out, threads
 *
 * The link wraps the allocator (-Wl,--wrap=...), so that the n-th allocation can fail and every
 * block is counted.
 */
#include "lowend.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif
void *__real_malloc(size_t n);
void *__real_realloc(void *p, size_t n);
int __real_posix_memalign(void **p, size_t a, size_t n);
void __real_free(void *p);
void *__wrap_malloc(size_t n);
void *__wrap_realloc(void *p, size_t n);
int __wrap_posix_memalign(void **p, size_t a, size_t n);
void __wrap_free(void *p);

static int armed;           /* count and maybe fail; off while threads run */
static unsigned long calls, fail_at;
static long live;

static int refuse(void) { return armed && ++calls == fail_at; }
void *__wrap_malloc(size_t n) {
    void *p = refuse() ? NULL : __real_malloc(n);
    if (armed && p) live++;
    return p;
}
void *__wrap_realloc(void *q, size_t n) {
    void *p = refuse() ? NULL : __real_realloc(q, n);
    if (armed && p && !q) live++;
    return p;
}
int __wrap_posix_memalign(void **p, size_t a, size_t n) {
    int e = refuse() ? 12 : __real_posix_memalign(p, a, n);
    if (armed && !e) live++;
    return e;
}
void __wrap_free(void *p) {
    if (armed && p) live--;
    __real_free(p);
}
#ifdef __cplusplus
}
#endif

static int bad, checks;
#define CHECK(c) (checks++, (c) ? (void)0 : (void)(bad++, fprintf(stderr, "api_test: %d: %s\n", __LINE__, #c)))

typedef lowend_status (*call)(const char *, size_t, const lowend_options *, lowend_result *);
static const call calls_of[3] = {lowend_check, lowend_optimize, lowend_assemble};

static char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        exit(2);
    }
    size_t cap = 1 << 22;
    char *p = (char *)malloc(cap);
    *n = fread(p, 1, cap, f);
    fclose(f);
    return p;
}

static lowend_options level(int l) {
    lowend_options o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o;
    o.level = l;
    return o;
}

static int blank(const lowend_result *r) { return !r->text && !r->len && !r->messages && !r->drops; }
static int says(const lowend_result *r, const char *s) { return r->messages && strstr(r->messages, s) != NULL; }

static void arguments(void) {
    const char *ok = "gir 1 ptrbits=64\n";
    char v[64];
    snprintf(v, sizeof v, "%d.%d.%d", LOWEND_VERSION_MAJOR, LOWEND_VERSION_MINOR, LOWEND_VERSION_PATCH);
    CHECK(strcmp(lowend_version(), v) == 0);
    lowend_result_free(NULL);
    for (int k = 0; k < 3; k++) {
        lowend_result r;
        memset(&r, 0x5a, sizeof r); /* what it held is not looked at */
        CHECK(calls_of[k](NULL, 0, NULL, &r) == LOWEND_BAD_ARGUMENT && says(&r, "null") && !r.text);
        lowend_result_free(&r);
        CHECK(blank(&r));
        lowend_result_free(&r);
        CHECK(calls_of[k](ok, strlen(ok), NULL, NULL) == LOWEND_BAD_ARGUMENT);
        CHECK(calls_of[k]("", 0, NULL, &r) == LOWEND_BAD_INPUT && says(&r, "input:1:1:") && !r.text);
        lowend_result_free(&r);
        CHECK(calls_of[k](ok, strlen(ok), NULL, &r) == LOWEND_OK && !r.messages && !r.drops);
        CHECK(k == 0 ? !r.text && !r.len : r.text && strlen(r.text) == r.len);
        lowend_result_free(&r);

        lowend_options o = level(1);
        o.file_name = "a file";
        CHECK(calls_of[k]("gir 1 ptrbits=64\n\nfunc", 22, &o, &r) == LOWEND_BAD_INPUT && says(&r, "a file:3:"));
        lowend_result_free(&r);
        o = level(2);
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_BAD_ARGUMENT && says(&r, "level"));
        lowend_result_free(&r);
        o = level(1);
        o.size = 0;
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_BAD_ARGUMENT && says(&r, "size"));
        lowend_result_free(&r);
        o = level(1);
        o.ndisabled = 1;
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_BAD_ARGUMENT && says(&r, "disabled"));
        lowend_result_free(&r);
        const char *names[2] = {"isel", "nosuch"};
        o.disabled = names;
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_OK);
        lowend_result_free(&r);
        o.ndisabled = 2;
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_BAD_ARGUMENT && says(&r, "unknown pass 'nosuch'"));
        lowend_result_free(&r);

        o = level(1);
        o.target = "vax";
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_BAD_ARGUMENT && says(&r, "unknown target 'vax'"));
        lowend_result_free(&r);
        o.size = offsetof(lowend_options, target); /* a program built before target was there: not looked at */
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_OK);
        lowend_result_free(&r);
        o = level(1);
        o.no_places = 2;
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_BAD_ARGUMENT && says(&r, "no_places"));
        lowend_result_free(&r);
        o.size = offsetof(lowend_options, no_places); /* and one from before no_places */
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_OK);
        lowend_result_free(&r);
        o.size = offsetof(lowend_options, target) + 1;
        CHECK(calls_of[k](ok, strlen(ok), &o, &r) == LOWEND_BAD_ARGUMENT && says(&r, "size"));
        lowend_result_free(&r);

        static const char placed[] = "gir 1 ptrbits=64\ntrap 1 \"m\" exit=1\nfile 0 \"f.low\"\n\nfunc @g($0) -> (st) {\n  trap $0 code=1 !0:7\n}\n";
        for (int np = 0; k > 0 && np < 2; np++) {
            o = level(1);
            o.no_places = np;
            CHECK(calls_of[k](placed, sizeof placed - 1, &o, &r) == LOWEND_OK && r.text && (strstr(r.text, k == 1 ? "f.low" : ".loc") == NULL) == np);
            lowend_result_free(&r);
        }

        struct { lowend_options o; long more; } later; /* the options of a later version */
        memset(&later, 0, sizeof later);
        later.o = level(1);
        later.o.size = sizeof later;
        CHECK(calls_of[k](ok, strlen(ok), &later.o, &r) == LOWEND_OK);
        lowend_result_free(&r);
        later.more = 1;
        CHECK(calls_of[k](ok, strlen(ok), &later.o, &r) == LOWEND_BAD_ARGUMENT && says(&r, "does not know"));
        lowend_result_free(&r);
    }
}

/* Fails each allocation in turn: the answer is LOWEND_NO_MEMORY, or the whole right text when
 * lowend could do without; and nothing is left allocated. */
static void memory(const char *path, call f, int lv) {
    size_t n;
    char *gir = slurp(path, &n);
    lowend_options o = level(lv);
    lowend_result want, r;
    armed = 1;
    calls = fail_at = 0;
    live = 0;
    lowend_status st = f(gir, n, &o, &want);
    unsigned long total = calls, refused = 0;
    armed = 0;
    unsigned long step = total / 150 + 1;
    for (unsigned long k = 1; k <= total; k += k < 40 ? 1 : step) {
        armed = 1;
        calls = 0;
        fail_at = k;
        live = 0;
        lowend_status got = f(gir, n, &o, &r);
        int same = got == st && r.len == want.len && (!want.text || (r.text && !memcmp(r.text, want.text, r.len))) &&
                   (!want.messages || (r.messages && !strcmp(r.messages, want.messages)));
        if (got == LOWEND_NO_MEMORY) refused++;
        if (!(got == LOWEND_NO_MEMORY ? !r.text : same))
            fprintf(stderr, "%s: allocation %lu of %lu: status %d, %s", path, k, total, (int)got, r.messages ? r.messages : "\n");
        CHECK(got == LOWEND_NO_MEMORY ? !r.text : same);
        lowend_result_free(&r);
        CHECK(live == 0);
        armed = 0;
    }
    CHECK(refused > 0);
    lowend_result_free(&want);
    free(gir);
}

typedef struct {
    const char *gir;
    size_t n;
    const lowend_result *want;
    int wrong;
} job;

static void *worker(void *p) {
    job *j = (job *)p;
    for (int k = 0; k < 20; k++) {
        lowend_result r;
        if (lowend_assemble(j->gir, j->n, NULL, &r) != LOWEND_OK || r.len != j->want->len || memcmp(r.text, j->want->text, r.len)) j->wrong++;
        lowend_result_free(&r);
    }
    return NULL;
}

static void threads(const char *path) {
    size_t n;
    char *gir = slurp(path, &n);
    lowend_result want;
    CHECK(lowend_assemble(gir, n, NULL, &want) == LOWEND_OK);
    pthread_t t[4];
    job j[4];
    for (int k = 0; k < 4; k++) {
        j[k].gir = gir;
        j[k].n = n;
        j[k].want = &want;
        j[k].wrong = 0;
        if (pthread_create(&t[k], NULL, worker, &j[k])) exit(2);
    }
    for (int k = 0; k < 4; k++) {
        pthread_join(t[k], NULL);
        CHECK(j[k].wrong == 0);
    }
    lowend_result_free(&want);
    free(gir);
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "self")) {
        arguments();
        for (int k = 2; k < argc; k++) {
            memory(argv[k], lowend_check, 1);
            memory(argv[k], lowend_optimize, 1);
            memory(argv[k], lowend_assemble, 0);
            memory(argv[k], lowend_assemble, 1);
        }
        threads(argv[2]);
        printf("api_test: %d checks, %d failures\n", checks, bad);
        return bad != 0;
    }
    if (argc != 4) return 2;
    size_t n;
    char *gir = slurp(argv[3], &n);
    lowend_options o = level(atoi(argv[2]));
    o.file_name = argv[3];
    lowend_result r;
    lowend_status st = calls_of[argv[1][0] == 'c' ? 0 : argv[1][0] == 'o' ? 1 : 2](gir, n, &o, &r);
    if (r.text) fwrite(r.text, 1, r.len, stdout);
    if (r.messages) fputs(r.messages, stderr);
    lowend_result_free(&r);
    free(gir);
    return (int)st;
}
