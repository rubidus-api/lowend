/* Tests for the spellings of the `.gir` text (g_text.h): canonical integers and floats, the
 * other integer spellings the reader accepts, the float hint, UTF-8, strings and symbols.
 * Every canonical spelling of random bit patterns reads back to the same bits. */
#include "g_text.h"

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

static uint64_t rng(uint64_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static void int_is(uint64_t lo, uint64_t hi, unsigned bits, const char *want) {
    char buf[G_TEXT_NUM_MAX];
    size_t n = g_text_int(buf, lo, hi, bits);
    bool ok = n == strlen(want) && strcmp(buf, want) == 0;
    CHECK(ok);
    if (!ok) fprintf(stderr, "text_test: i%u %llx:%llx is %s, wanted %s\n", bits, (unsigned long long)hi,
                     (unsigned long long)lo, buf, want);
}

static void test_int_text(void) {
    int_is(255, 0, 8, "255");
    int_is(UINT64_MAX, 0, 64, "-1");
    int_is(100000, 0, 64, "0x00000000000186a0");
    int_is(65535, 0, 64, "65535");
    int_is(65536, 0, 64, "0x0000000000010000");
    int_is((uint64_t)-65536, 0, 64, "-65536");
    int_is((uint64_t)-65537, 0, 64, "0xfffffffffffeffff");
    int_is(0x8000, 0, 16, "32768");
    int_is(0xFFFF, 0, 16, "65535");
    int_is(65536, 0, 32, "0x00010000");
    int_is(0xFFFFFFFFu, 0, 32, "-1");
    int_is(1, 0, 1, "1");
    int_is(0, 1, 128, "0x00000000000000010000000000000000");
    int_is(UINT64_MAX, UINT64_MAX, 128, "-1");
    int_is((uint64_t)-70000, UINT64_MAX, 128, "0xfffffffffffffffffffffffffffeee90");
}

static void value_is(const char *s, unsigned bits, bool ok, uint64_t lo, uint64_t hi) {
    uint64_t l = 0, h = 0;
    bool got = g_text_int_value(s, strlen(s), bits, &l, &h);
    bool good = got == ok && (!ok || (l == lo && h == hi));
    CHECK(good);
    if (!good) fprintf(stderr, "text_test: '%s' as i%u: %d %llx:%llx\n", s, bits, got, (unsigned long long)h,
                       (unsigned long long)l);
}

static void test_int_value(void) {
    value_is("255", 8, true, 255, 0);
    value_is("-1", 8, true, 255, 0);
    value_is("-128", 8, true, 128, 0);
    value_is("-129", 8, false, 0, 0);
    value_is("256", 8, false, 0, 0);
    value_is("0xff", 8, true, 255, 0);
    value_is("0x0ff", 8, false, 0, 0); /* more digits than the width */
    value_is("0xFF", 8, false, 0, 0);  /* upper case */
    value_is("00", 8, false, 0, 0);    /* a leading zero */
    value_is("-0", 8, true, 0, 0);
    value_is("-0", 1, false, 0, 0);
    value_is("0x1", 1, true, 1, 0);
    value_is("0x2", 1, false, 0, 0);
    value_is("-0x1", 8, false, 0, 0);
    value_is("", 8, false, 0, 0);
    value_is("-", 8, false, 0, 0);
    value_is("0x", 8, false, 0, 0);
    value_is("0x1p+0", 64, false, 0, 0);
    value_is("inf", 64, false, 0, 0);
    value_is("18446744073709551615", 64, true, UINT64_MAX, 0);
    value_is("18446744073709551616", 64, false, 0, 0);
    value_is("-9223372036854775808", 64, true, UINT64_C(1) << 63, 0);
    value_is("-9223372036854775809", 64, false, 0, 0);
    value_is("340282366920938463463374607431768211455", 128, true, UINT64_MAX, UINT64_MAX);
    value_is("340282366920938463463374607431768211456", 128, false, 0, 0);
    value_is("-170141183460469231731687303715884105728", 128, true, 0, UINT64_C(1) << 63);
    value_is("-170141183460469231731687303715884105729", 128, false, 0, 0);
    value_is("999999999999999999999999999999999999999999", 128, false, 0, 0);
    value_is("0x00000000000000010000000000000000", 128, true, 0, 1);
}

static void test_int_round_trip(void) {
    static const unsigned widths[] = {1, 8, 16, 32, 64, 128};
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    for (unsigned w = 0; w < sizeof widths / sizeof widths[0]; w++) {
        unsigned bits = widths[w];
        for (unsigned it = 0; it < 40000; it++) {
            uint64_t lo = rng(&seed), hi = rng(&seed);
            unsigned shift = (unsigned)(rng(&seed) % 70); /* small values too */
            if (shift < 64) lo >>= shift;
            if (bits < 64) lo &= (UINT64_C(1) << bits) - 1;
            if (bits <= 64) hi = 0;
            if (it & 1) { lo = ~lo; if (bits < 64) lo &= (UINT64_C(1) << bits) - 1; if (bits == 128) hi = ~hi; }
            char buf[G_TEXT_NUM_MAX];
            size_t n = g_text_int(buf, lo, hi, bits);
            uint64_t l, h;
            bool ok = g_text_int_value(buf, n, bits, &l, &h) && l == lo && h == hi;
            CHECK(ok);
            if (!ok) { fprintf(stderr, "text_test: i%u %s does not read back\n", bits, buf); return; }
        }
    }
}

static void float_is(uint64_t bits, unsigned width, const char *want) {
    char buf[G_TEXT_NUM_MAX];
    g_text_float(buf, bits, width);
    bool ok = strcmp(buf, want) == 0;
    CHECK(ok);
    if (!ok) fprintf(stderr, "text_test: f%u %llx is %s, wanted %s\n", width, (unsigned long long)bits, buf, want);
}

static void fvalue_is(const char *s, unsigned width, bool ok, uint64_t bits) {
    uint64_t b = 0;
    bool got = g_text_float_value(s, strlen(s), width, &b);
    bool good = got == ok && (!ok || b == bits);
    CHECK(good);
    if (!good) fprintf(stderr, "text_test: '%s' as f%u: %d %llx\n", s, width, got, (unsigned long long)b);
}

static void loose_is(const char *s, unsigned width, bool ok, uint64_t bits) {
    uint64_t b = 0;
    bool got = g_text_float_loose(s, strlen(s), width, &b);
    bool good = got == ok && (!ok || b == bits);
    CHECK(good);
    if (!good) fprintf(stderr, "text_test: loose '%s' as f%u: %d %llx\n", s, width, got, (unsigned long long)b);
}

static void test_floats(void) {
    float_is(0x3FF8000000000000ull, 64, "0x1.8p+0");
    float_is(0x3FE0000000000000ull, 64, "0x1p-1");
    float_is(0, 64, "0x0p+0");
    float_is(0x8000000000000000ull, 64, "-0x0p+0");
    float_is(1, 64, "0x0.0000000000001p-1022");
    float_is(0x0008000000000000ull, 64, "0x0.8p-1022");
    float_is(0x7FF0000000000000ull, 64, "inf");
    float_is(0xFFF0000000000000ull, 64, "-inf");
    float_is(0x7FF8000000000000ull, 64, "nan");
    float_is(0xFFF8000000000000ull, 64, "-nan");
    float_is(0x7FF0000000000001ull, 64, "nan:0x1");
    float_is(0x3FC00000u, 32, "0x1.8p+0");
    float_is(1, 32, "0x0.000002p-126");
    float_is(0x7FC00000u, 32, "nan");
    float_is(0x7F800001u, 32, "nan:0x1");
    float_is(0x7F7FFFFFu, 32, "0x1.fffffep+127");

    fvalue_is("0x1.8p+0", 64, true, 0x3FF8000000000000ull);
    fvalue_is("-0x0p+0", 64, true, 0x8000000000000000ull);
    fvalue_is("0x0.8p-1022", 64, true, 0x0008000000000000ull);
    fvalue_is("nan:0x1", 64, true, 0x7FF0000000000001ull);
    fvalue_is("0x1.80p+0", 64, false, 0);         /* a trailing zero */
    fvalue_is("0x1.8p0", 64, false, 0);           /* no exponent sign */
    fvalue_is("0x2p+0", 64, false, 0);
    fvalue_is("0x1p+1024", 64, false, 0);
    fvalue_is("0x1p-1023", 64, false, 0);         /* a subnormal written as normal */
    fvalue_is("0x0p+1", 64, false, 0);
    fvalue_is("nan:0x8000000000000", 64, false, 0); /* the quiet NaN is `nan` */
    fvalue_is("nan:0x0", 64, false, 0);
    fvalue_is("0x1.000001p+0", 32, false, 0);     /* more bits than f32 holds */
    fvalue_is("1.5", 64, false, 0);

    loose_is("3", 64, true, 0x4008000000000000ull);
    loose_is("0x1.80p+0", 64, true, 0x3FF8000000000000ull);
    loose_is("0x10", 64, true, 0x4030000000000000ull);
    loose_is("-0", 64, true, 0x8000000000000000ull);
    loose_is("0x1.000001p+0", 32, false, 0);
    loose_is("0x1.000001p+0", 64, true, 0x3FF0000010000000ull);
    loose_is("0x1p-1074", 64, true, 1);
    loose_is("0x1p-1075", 64, false, 0);
    loose_is("0x1p+1024", 64, false, 0);
    loose_is("0x.8p+1", 64, true, 0x3FF0000000000000ull);
    loose_is("inf", 64, false, 0);
}

static void test_float_round_trip(void) {
    uint64_t seed = 0x2545F4914F6CDD1Dull;
    for (unsigned it = 0; it < 200000; it++) {
        uint64_t r = rng(&seed);
        unsigned width = (it & 1) ? 32 : 64;
        uint64_t bits = width == 32 ? r & 0xFFFFFFFFu : r;
        if ((it & 7) == 2) bits &= width == 32 ? 0x807FFFFFu : 0x800FFFFFFFFFFFFFull;  /* subnormals */
        if ((it & 7) == 4) bits |= width == 32 ? 0x7F800000u : 0x7FF0000000000000ull;  /* NaN, inf */
        char buf[G_TEXT_NUM_MAX];
        size_t n = g_text_float(buf, bits, width);
        uint64_t b, l;
        bool ok = g_text_float_value(buf, n, width, &b) && b == bits;
        bool ok2 = (bits & (width == 32 ? 0x7F800000u : 0x7FF0000000000000ull)) ==
                       (width == 32 ? 0x7F800000u : 0x7FF0000000000000ull) ||
                   (g_text_float_loose(buf, n, width, &l) && l == bits);
        CHECK(ok && ok2);
        if (!ok || !ok2) { fprintf(stderr, "text_test: f%u %s does not read back\n", width, buf); return; }
    }
}

static void test_strings(void) {
    static const struct { const char *s; size_t len; } bad[] = {
        {"\xc0\x80", 2}, {"\xc1\xbf", 2}, {"\xe0\x80\x80", 3}, {"\xed\xa0\x80", 3}, {"\xf4\x90\x80\x80", 4},
        {"\xf5\x80\x80\x80", 4}, {"\x80", 1}, {"\xe2\x82", 2},
    };
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++)
        CHECK(g_text_utf8_len((const unsigned char *)bad[k].s, bad[k].len) == 0);
    CHECK(g_text_utf8_len((const unsigned char *)"\xf0\x9f\x98\x80", 4) == 4);
    CHECK(g_text_utf8_len((const unsigned char *)"\xed\x95\x9c", 3) == 3);
    CHECK(g_text_utf8_len((const unsigned char *)"\xed\x9f\xbf", 3) == 3);
    CHECK(g_text_utf8_len((const unsigned char *)"a", 1) == 1);

    char mem[256];
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink m;
    g_memsink_init(&m, &a);
    static const char in[] = "a\"\\\x01\x7f\xed\x95\x9c\xff";
    g_text_put_str(&m.sink, in, sizeof in - 1);
    static const char want[] = "\"a\\\"\\\\\\x01\\x7f\xed\x95\x9c\\xff\"";
    CHECK(m.len == sizeof want - 1 && memcmp(m.data, want, m.len) == 0);
    g_memsink_init(&m, &a);
    g_text_put_sym(&m.sink, "a.b$1", 5);
    g_text_put_sym(&m.sink, "odd name", 8);
    g_text_put_sym(&m.sink, "", 0);
    snprintf(mem, sizeof mem, "%.*s", (int)m.len, m.data);
    CHECK(strcmp(mem, "@a.b$1@\"odd name\"@\"\"") == 0);
    CHECK(!g_text_sym_plain("\xed\x95\x9c", 3));
    g_arena_free(&a);
}

int main(void) {
    test_int_text();
    test_int_value();
    test_int_round_trip();
    test_floats();
    test_float_round_trip();
    test_strings();
    printf("text_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
