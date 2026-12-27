/* Unit tests for the base library (g_base): arena, vectors, errors, output sinks. */
#include "g_base.h"

#include <stdint.h>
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

static void test_errors(void) {
    CHECK(strcmp(g_err_name(G_OK), "G_OK") == 0);
    CHECK(strcmp(g_err_name(G_ERR_NOMEM), "G_ERR_NOMEM") == 0);
    CHECK(strcmp(g_err_name(G_ERR_OVERFLOW), "G_ERR_OVERFLOW") == 0);
    CHECK(strcmp(g_err_name(G_ERR_INVALID_ARG), "G_ERR_INVALID_ARG") == 0);
    CHECK(strcmp(g_err_name(G_ERR_IO), "G_ERR_IO") == 0);
    CHECK(strcmp(g_err_name(G_ERR_PARSE), "G_ERR_PARSE") == 0);
    CHECK(strcmp(g_err_name(G_ERR_VERIFY), "G_ERR_VERIFY") == 0);
    CHECK(strcmp(g_err_name((g_err)999), "G_ERR_UNKNOWN") == 0);
}

static void test_arena(void) {
    g_arena a;
    g_arena_init(&a, 256);
    void *p = nullptr;

    /* Alignment and zero fill. */
    for (size_t align = 1; align <= 64; align *= 2) {
        CHECK(g_arena_alloc(&a, 3, align, &p) == G_OK);
        CHECK(((uintptr_t)p % align) == 0);
        CHECK(memcmp(p, "\0\0\0", 3) == 0);
    }

    /* Many small allocations cross chunk boundaries and stay distinct. */
    unsigned char *prev = nullptr;
    for (int i = 0; i < 1000; i++) {
        unsigned char *q = nullptr;
        CHECK(g_arena_alloc(&a, 24, 8, (void **)&q) == G_OK);
        q[0] = (unsigned char)i;
        if (prev) CHECK(prev[0] == (unsigned char)(i - 1));
        prev = q;
    }

    /* An allocation larger than the chunk size gets its own chunk. */
    CHECK(g_arena_alloc(&a, 10000, 16, &p) == G_OK);
    memset(p, 0xab, 10000);

    /* Bad arguments are errors, not crashes. */
    CHECK(g_arena_alloc(&a, 0, 8, &p) == G_ERR_INVALID_ARG);
    CHECK(g_arena_alloc(&a, 8, 3, &p) == G_ERR_INVALID_ARG);
    CHECK(g_arena_alloc(&a, SIZE_MAX, 8, &p) == G_ERR_OVERFLOW);
    CHECK(g_arena_alloc(&a, SIZE_MAX - 4, 8, &p) == G_ERR_OVERFLOW);

    g_arena_free(&a);
    g_arena_free(&a); /* freeing twice is harmless */
}

typedef struct {
    uint32_t a;
    uint64_t b;
} pair;

static void test_vec(void) {
    g_arena a;
    g_arena_init(&a, 0);
    g_vec v;
    g_vec_init(&v, sizeof(pair), alignof(pair));
    CHECK(v.len == 0);

    for (uint32_t i = 0; i < 100000; i++) {
        pair e = {i, (uint64_t)i * 3};
        uint32_t at = UINT32_MAX;
        CHECK(g_vec_push(&v, &a, &e, &at) == G_OK);
        if (at != i) {
            CHECK(at == i);
            break;
        }
    }
    CHECK(v.len == 100000);
    CHECK(((pair *)g_vec_at(&v, 77777))->b == 77777u * 3);
    CHECK(((uintptr_t)g_vec_at(&v, 1) % alignof(pair)) == 0);

    /* 32-bit indices: a capacity past G_INDEX_MAX is an overflow error, never a wrap. */
    CHECK(g_vec_reserve(&v, &a, (uint64_t)G_INDEX_MAX + 1) == G_ERR_OVERFLOW);
    CHECK(g_vec_reserve(&v, &a, UINT64_MAX) == G_ERR_OVERFLOW);
    CHECK(v.len == 100000);

    /* Bytes past the allocation limit are an overflow error, never an attempt. */
    g_vec big;
    g_vec_init(&big, UINT32_MAX, 1);
    CHECK(g_vec_reserve(&big, &a, G_INDEX_MAX) == G_ERR_OVERFLOW);
    void *huge = nullptr;
    CHECK(g_arena_alloc(&a, G_ALLOC_LIMIT + 1, 8, &huge) == G_ERR_OVERFLOW);

    /* A full vector refuses the next push. */
    g_vec full;
    g_vec_init(&full, 1, 1);
    full.len = G_INDEX_MAX;
    full.cap = G_INDEX_MAX;
    unsigned char byte = 1;
    uint32_t at = 0;
    CHECK(g_vec_push(&full, &a, &byte, &at) == G_ERR_OVERFLOW);

    g_arena_free(&a);
}

static void test_mem_sink(void) {
    g_arena a;
    g_arena_init(&a, 64);
    g_memsink m;
    g_memsink_init(&m, &a);
    g_sink *s = &m.sink;

    g_put(s, "abc");
    g_putn(s, "defgh", 2);
    g_put(s, " ");
    g_put_u64(s, 0);
    g_put(s, " ");
    g_put_u64(s, UINT64_MAX);
    g_put(s, " ");
    g_put_i64(s, INT64_MIN);
    g_put(s, " ");
    g_put_i64(s, -42);
    CHECK(g_sink_err(s) == G_OK);
    const char *want = "abcde 0 18446744073709551615 -9223372036854775808 -42";
    CHECK(m.len == strlen(want));
    CHECK(memcmp(m.data, want, m.len) == 0);

    /* Long output grows the buffer across many chunks. */
    for (int i = 0; i < 5000; i++) g_put(s, "0123456789");
    CHECK(g_sink_err(s) == G_OK);
    CHECK(m.len == strlen(want) + 50000);
    CHECK(memcmp(m.data + m.len - 10, "0123456789", 10) == 0);
    g_arena_free(&a);
}

static g_err refuse_write(g_sink *s, const char *p, size_t n) {
    (void)s;
    (void)p;
    (void)n;
    return G_ERR_IO;
}

static void test_sink_errors_stick(void) {
    g_sink s = {.write = refuse_write, .err = G_OK};
    g_put(&s, "x");
    CHECK(g_sink_err(&s) == G_ERR_IO);
    g_put_u64(&s, 7); /* later writes do nothing and keep the first error */
    CHECK(g_sink_err(&s) == G_ERR_IO);
}

static void test_file_sink(void) {
    FILE *f = tmpfile();
    CHECK(f != nullptr);
    if (!f) return;
    g_filesink fs;
    g_filesink_init(&fs, f);
    g_put(&fs.sink, "hello ");
    g_put_i64(&fs.sink, 12);
    CHECK(g_sink_err(&fs.sink) == G_OK);
    rewind(f);
    char buf[32] = {0};
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    CHECK(n == 8 && memcmp(buf, "hello 12", 8) == 0);
    fclose(f);
}

/* No hidden state: the same work done twice in one process gives the same output. */
static void build_text(g_arena *a, g_memsink *m) {
    g_memsink_init(m, a);
    for (int64_t i = -50; i < 50; i++) {
        g_put_i64(&m->sink, i * 1234567);
        g_put(&m->sink, "\n");
    }
}

static void test_repeatable(void) {
    g_arena a1, a2;
    g_arena_init(&a1, 0);
    g_arena_init(&a2, 0);
    g_memsink m1, m2;
    build_text(&a1, &m1);
    build_text(&a2, &m2);
    CHECK(m1.len == m2.len && memcmp(m1.data, m2.data, m1.len) == 0);
    g_arena_free(&a1);
    g_arena_free(&a2);
}

int main(void) {
    test_errors();
    test_arena();
    test_vec();
    test_mem_sink();
    test_sink_errors_stick();
    test_file_sink();
    test_repeatable();
    if (failures) {
        fprintf(stderr, "base_test: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("base_test: ok (%d checks)\n", checks);
    return 0;
}
