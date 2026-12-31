/* a64_test.c - the aarch64 table and its text.
 *
 *   a64_test OUT.s    checks spellings written by hand and what must be refused, holds the rule for
 *                     logical immediates against a list of all of them, and writes every form of
 *                     every row to OUT.s for tests/a64_asm.sh
 */
#include "t_a64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c)                                                                            \
    do {                                                                                    \
        checks++;                                                                           \
        if (!(c)) {                                                                         \
            failures++;                                                                     \
            printf("a64_test: FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                   \
        }                                                                                   \
    } while (0)
#define OK(e) CHECK((e) == G_OK)
#define N M_NONE

typedef struct {
    m_mod *m;
    m_func *f;
    uint32_t data, ext, xname; /* a data symbol, an extern, an extern named as a register */
    g_arena *a;
    long forms;
} ctx;

static m_opnd R(unsigned r) { return m_preg(r, M_USE); }
static m_opnd D(unsigned r) { return m_preg(r, M_DEF); }
static m_opnd MEM(ctx *c, uint32_t base, uint32_t index, unsigned scale, int32_t disp, uint32_t sym) {
    m_mem x = {.base = base, .index = index, .base_phys = base != N, .index_phys = index != N, .scale = (uint8_t)scale,
               .disp = disp, .sym = sym, .slot = N};
    uint32_t i = N;
    OK(m_mem_new(c->m, c->f, &x, &i));
    return m_memop(i);
}

/* The text of one instruction, or null when it is refused. */
static const char *text(ctx *c, unsigned op, unsigned width, unsigned cc, const m_opnd *ops, uint32_t n) {
    uint32_t i = N;
    OK(m_emit(c->m, c->f, c->f->entry, op, width, cc, ops, n, N, &i));
    if (i == N) return "(not made)";
    g_memsink t;
    g_memsink_init(&t, c->a);
    if (t_a64_inst_text(c->m, c->f, 3, m_func_inst(c->f, i), &t.sink) != G_OK) return nullptr;
    g_putn(&t.sink, "", 1);
    return t.data;
}

static void spelled(ctx *c, int line, const char *want, unsigned op, unsigned width, unsigned cc, const m_opnd *ops, uint32_t n) {
    const char *got = text(c, op, width, cc, ops, n);
    checks++;
    if (want == got || (want && got && strcmp(want, got) == 0)) return;
    failures++;
    printf("a64_test: FAIL line %d: want `%s`, got `%s`\n", line, want ? want : "(refused)", got ? got : "(refused)");
}
#define SP(want, op, w, cc, ...)                                                            \
    spelled(c, __LINE__, want, T_A64_##op, w, cc, (const m_opnd[]){__VA_ARGS__}, sizeof((const m_opnd[]){__VA_ARGS__}) / sizeof(m_opnd))
#define NO(op, w, cc, ...) SP(nullptr, op, w, cc, __VA_ARGS__)

/* Two instructions written as one: want, or null when each must be written alone. The text goes to o too. */
typedef struct { unsigned op, width, cc; m_opnd ops[2]; uint32_t n; } half;
static void paired(ctx *c, g_sink *o, int line, const char *want, bool near, half a, half b) {
    uint32_t i = N, j = N;
    OK(m_emit(c->m, c->f, c->f->entry, a.op, a.width, a.cc, a.ops, a.n, N, &i));
    OK(m_emit(c->m, c->f, c->f->entry, b.op, b.width, b.cc, b.ops, b.n, N, &j));
    g_memsink t;
    g_memsink_init(&t, c->a);
    bool one = false;
    OK(t_a64_pair_text(c->m, c->f, 3, m_func_inst(c->f, i), m_func_inst(c->f, j), near, &t.sink, &one));
    CHECK(one || t.len == 0);
    g_putn(&t.sink, "", 1);
    checks++;
    if (one != (want != nullptr) || (want && strcmp(want, t.data) != 0)) {
        failures++;
        printf("a64_test: FAIL line %d: want `%s`, got `%s`\n", line, want ? want : "(two)", one ? t.data : "(two)");
    }
    if (one) g_put(o, "\t"), g_put(o, t.data), g_put(o, "\n"), c->forms++;
}
#define H(op, w, cc, ...) (half){T_A64_##op, w, cc, {__VA_ARGS__}, sizeof((const m_opnd[]){__VA_ARGS__}) / sizeof(m_opnd)}
#define AT(base, disp) MEM(c, base, N, 1, disp, N)
#define TWO(want, ...) paired(c, o, __LINE__, want, true, __VA_ARGS__)
static void test_pairs(ctx *c, g_sink *o) {
    const m_opnd L = m_blockop(0, N, 0), zero = m_imm(0);
    const unsigned d1 = A_V0 + 1, d2 = A_V0 + 2;
#define LD(w, r, base, disp) H(MOV, w, 0, D(r), AT(base, disp))
#define ST(w, r, base, disp) H(MOV, w, 0, AT(base, disp), R(r))
    TWO("ldp x1, x2, [x3]", LD(8, 1, 3, 0), LD(8, 2, 3, 8));
    TWO("ldp x2, x1, [x3]", LD(8, 1, 3, 8), LD(8, 2, 3, 0));
    TWO("ldp x1, x3, [x3, #504]", LD(8, 1, 3, 504), LD(8, 3, 3, 512));
    TWO("ldp x20, x19, [x29, #-16]", LD(8, 19, A_X29, -8), LD(8, 20, A_X29, -16));
    TWO("ldp w1, w2, [sp, #-256]", LD(4, 1, A_SP, -256), LD(4, 2, A_SP, -252));
    TWO("stp x1, x1, [sp, #-512]", ST(8, 1, A_SP, -512), ST(8, 1, A_SP, -504));
    TWO("stp x3, x4, [x3, #16]", ST(8, 3, 3, 16), ST(8, 4, 3, 24));
    TWO("stp w4, wzr, [x3, #252]", H(STZ, 4, 0, AT(3, 256)), ST(4, 4, 3, 252));
    TWO("stp xzr, xzr, [sp]", H(STZ, 8, 0, AT(A_SP, 0)), H(STZ, 8, 0, AT(A_SP, 8)));
    TWO("ldp q1, q2, [x3, #-1024]", H(FMOV, 16, 0, D(d1), AT(3, -1024)), H(FMOV, 16, 0, D(d2), AT(3, -1008)));
    TWO("stp d2, d1, [x3, #8]", H(FMOV, 8, 0, AT(3, 16), R(d1)), H(FMOV, 8, 0, AT(3, 8), R(d2)));
    TWO("ldp s1, s2, [x3]", H(FMOV, 4, 0, D(d1), AT(3, 0)), H(FMOV, 4, 0, D(d2), AT(3, 4)));
    static const char *const no = nullptr;
    TWO(no, LD(8, 3, 3, 0), LD(8, 2, 3, 8));   /* the second reads the new x3 */
    TWO(no, LD(8, 1, 3, 0), LD(8, 1, 3, 8));   /* one register twice */
    TWO(no, LD(8, 1, 3, 0), LD(8, 2, 4, 8));   /* two bases */
    TWO(no, LD(8, 1, 3, 0), LD(8, 2, 3, 16));  /* a hole */
    TWO(no, LD(8, 1, 3, 0), LD(8, 2, 3, 4));   /* they meet */
    TWO(no, LD(8, 1, 3, 512), LD(8, 2, 3, 520)); /* out of reach */
    TWO(no, LD(4, 1, 3, -260), LD(4, 2, 3, -256));
    TWO(no, LD(8, 1, 3, 4), LD(8, 2, 3, 12));  /* no multiple of the size */
    TWO(no, LD(8, 1, 3, 0), LD(4, 2, 3, 8));   /* two sizes */
    TWO(no, LD(8, 1, 3, 0), ST(8, 2, 3, 8));   /* a load and a store */
    TWO(no, LD(2, 1, 3, 0), LD(2, 2, 3, 2));   /* there is none so small */
    TWO(no, LD(8, 1, 3, 0), H(FMOV, 8, 0, D(d2), AT(3, 8)));
    TWO(no, LD(8, 1, 3, 0), H(MOV, 8, 0, D(2), MEM(c, 3, 4, 1, 0, N)));
    TWO(no, H(MOV, 8, 0, D(1), R(2)), H(MOV, 8, 0, D(3), R(4)));
#define CB(want, near, op, w, r, k, cc) paired(c, o, __LINE__, want, near, H(op, w, 0, R(r), k), H(BCC, 0, cc, L))
    CB("cbz x1, .L3_0", false, CMP, 8, 1, zero, A_CC_EQ);
    CB("cbnz w1, .L3_0", false, CMP, 4, 1, zero, A_CC_NE);
    CB("cbnz w1, .L3_0", true, CMP, 4, 1, zero, A_CC_HI);
    CB("cbz x1, .L3_0", true, CMP, 8, 1, zero, A_CC_LS);
    CB("tbnz x1, #63, .L3_0", true, CMP, 8, 1, zero, A_CC_LT);
    CB("tbz w1, #31, .L3_0", true, CMP, 4, 1, zero, A_CC_GE);
    CB("tbnz w1, #31, .L3_0", true, CMP, 4, 1, zero, A_CC_MI);
    CB("tbz x1, #63, .L3_0", true, CMP, 8, 1, zero, A_CC_PL);
    CB("tbz w1, #0, .L3_0", true, TST, 8, 1, m_imm(1), A_CC_EQ);
    CB("tbnz w1, #31, .L3_0", true, TST, 4, 1, m_imm(-0x7fffffff - 1), A_CC_NE);
    CB("tbnz x1, #32, .L3_0", true, TST, 8, 1, m_imm(1ll << 32), A_CC_NE);
    CB(no, false, TST, 8, 1, m_imm(1), A_CC_EQ);  /* out of reach */
    CB(no, false, CMP, 8, 1, zero, A_CC_LT);
    CB(no, true, CMP, 8, 1, zero, A_CC_GT);
    CB(no, true, CMP, 8, 1, zero, A_CC_HS);
    CB(no, true, CMP, 8, 1, m_imm(1), A_CC_EQ);
    CB(no, true, CMP, 8, 1, R(2), A_CC_EQ);
    CB(no, true, TST, 8, 1, m_imm(3), A_CC_EQ);
    CB(no, true, TST, 8, 1, m_imm(1), A_CC_LT);
    CB(no, true, CMN, 8, 1, zero, A_CC_EQ);
}

static void test_spelled(ctx *c) {
    const unsigned d1 = A_V0 + 1, d2 = A_V0 + 2, d9 = A_V31;
    SP("mov x0, x1", MOV, 8, 0, D(0), R(1));
    SP("mov w0, w1", MOV, 1, 0, D(0), R(1));
    SP("mov x29, sp", MOV, 8, 0, D(A_X29), R(A_SP));
    SP("ldr x3, [sp, #16]", MOV, 8, 0, D(3), MEM(c, A_SP, N, 1, 16, N));
    SP("ldur x3, [x29, #-8]", MOV, 8, 0, D(3), MEM(c, A_X29, N, 1, -8, N));
    SP("ldur w3, [x4, #7]", MOV, 4, 0, D(3), MEM(c, 4, N, 1, 7, N));
    SP("ldrb w3, [x4, #4095]", MOV, 1, 0, D(3), MEM(c, 4, N, 1, 4095, N));
    SP("strh w3, [x4, x5, lsl #1]", MOV, 2, 0, MEM(c, 4, 5, 2, 0, N), R(3));
    SP("sturb w3, [x4, #-1]", MOV, 1, 0, MEM(c, 4, N, 1, -1, N), R(3));
    SP("str x3, [x4, #32760]", MOV, 8, 0, MEM(c, 4, N, 1, 32760, N), R(3));
    SP("str x3, [sp, x17]", MOV, 8, 0, MEM(c, A_SP, A_X17, 1, 0, N), R(3));
    NO(MOV, 8, 0, D(3), MEM(c, 4, N, 1, 32768, N));
    NO(MOV, 8, 0, D(3), MEM(c, 4, N, 1, 257, N));
    NO(MOV, 8, 0, D(3), MEM(c, 4, 5, 4, 0, N));   /* the scale is the size or nothing */
    NO(MOV, 8, 0, D(3), MEM(c, 4, 5, 8, 8, N));   /* an index and a displacement */
    NO(MOV, 8, 0, D(3), MEM(c, 4, A_SP, 1, 0, N)); /* sp is no index */
    NO(MOV, 8, 0, D(3), MEM(c, N, N, 1, 0, c->data));
    NO(MOV, 8, 0, D(3), R(d1));
    NO(MOV, 8, 0, MEM(c, 4, N, 1, 0, N), MEM(c, 5, N, 1, 0, N));
    SP("ldrsb w1, [x2]", LDSB, 4, 0, D(1), MEM(c, 2, N, 1, 0, N));
    SP("ldrsw x1, [x2, x3, lsl #2]", LDSW, 8, 0, D(1), MEM(c, 2, 3, 4, 0, N));
    SP("ldursh x1, [x2, #-2]", LDSH, 8, 0, D(1), MEM(c, 2, N, 1, -2, N));
    SP("movz x0, #0", MOVI, 8, 0, D(0), m_imm(0));
    SP("movz w0, #65535", MOVI, 4, 0, D(0), m_imm(65535));
    SP("movn x0, #0", MOVI, 8, 0, D(0), m_imm(-1));
    SP("movn w0, #0", MOVI, 4, 0, D(0), m_imm(-1));
    SP("movz x0, #1, lsl #48", MOVI, 8, 0, D(0), m_imm(1ll << 48));
    SP("movn x0, #4660", MOVI, 8, 0, D(0), m_imm(~0x1234ll));
    SP("movz w5, #22136\n\tmovk w5, #4660, lsl #16", MOVI, 4, 0, D(5), m_imm(0x12345678));
    SP("movz x5, #57072\n\tmovk x5, #39612, lsl #16\n\tmovk x5, #22136, lsl #32\n\tmovk x5, #4660, lsl #48", MOVI, 8, 0, D(5),
       m_imm(0x123456789abcdef0));
    SP("add x0, x1, #4095", LEA, 8, 0, D(0), MEM(c, 1, N, 1, 4095, N));
    SP("sub x0, x29, #4096", LEA, 8, 0, D(0), MEM(c, A_X29, N, 1, -4096, N));
    SP("add x0, x1, x2, lsl #4", LEA, 8, 0, D(0), MEM(c, 1, 2, 16, 0, N));
    SP("add x0, sp, x17", LEA, 8, 0, D(0), MEM(c, A_SP, A_X17, 1, 0, N));
    SP("adrp x9, lw_data+16\n\tadd x9, x9, :lo12:lw_data+16", LEA, 8, 0, D(9), MEM(c, N, N, 1, 16, c->data));
    SP("adrp x9, :got:lw_ext\n\tldr x9, [x9, :got_lo12:lw_ext]", LEA, 8, 0, D(9), MEM(c, N, N, 1, 0, c->ext));
    NO(LEA, 8, 0, D(9), MEM(c, N, N, 1, 8, c->ext));
    NO(LEA, 8, 0, D(9), MEM(c, 1, N, 1, 4097, N));
    SP("add w0, w1, #16773120", ADD, 4, 0, D(0), R(1), m_imm(0xfff000));
    SP("sub sp, sp, #32", SUB, 8, 0, D(A_SP), R(A_SP), m_imm(32));
    SP("subs x0, x1, x2", SUBS, 8, 0, D(0), R(1), R(2));
    NO(ADD, 8, 0, D(0), R(1), m_imm(-1));
    NO(ADD, 8, 0, D(0), R(1), m_imm(4097));
    SP("cmp w3, #0", CMP, 4, 0, R(3), m_imm(0));
    SP("cmn x3, #1", CMN, 8, 0, R(3), m_imm(1));
    SP("and w0, w1, #4294967280", AND, 4, 0, D(0), R(1), m_imm(-16));
    SP("and sp, x16, #-64", AND, 8, 0, D(A_SP), R(A_X16), m_imm(-64));
    SP("tst x1, #255", TST, 8, 0, R(1), m_imm(255));
    NO(AND, 8, 0, D(0), R(1), m_imm(0));
    NO(ORR, 4, 0, D(0), R(1), m_imm(-1));
    NO(EOR, 8, 0, D(0), R(1), m_imm(5));
    SP("lsl x0, x1, #63", LSL, 8, 0, D(0), R(1), m_imm(63));
    SP("asr w0, w1, w2", ASR, 4, 0, D(0), R(1), R(2));
    NO(LSR, 4, 0, D(0), R(1), m_imm(32));
    SP("ubfx x0, x1, #3, #61", UBFX, 8, 0, D(0), R(1), m_imm(3), m_imm(61));
    SP("ubfx w0, w1, #31, #1", UBFX, 4, 0, D(0), R(1), m_imm(31), m_imm(1));
    NO(UBFX, 4, 0, D(0), R(1), m_imm(31), m_imm(2));
    NO(UBFX, 8, 0, D(0), R(1), m_imm(64), m_imm(1));
    NO(UBFX, 8, 0, D(0), R(1), m_imm(3), m_imm(0));
    SP("extr x0, x1, x2, #7", EXTR, 8, 0, D(0), R(1), R(2), m_imm(7));
    SP("sxtw x0, w1", SXTW, 8, 0, D(0), R(1));
    SP("uxtb w0, w1", UXTB, 4, 0, D(0), R(1));
    SP("umull x0, w1, w2", UMULL, 8, 0, D(0), R(1), R(2));
    SP("msub x0, x1, x2, x3", MSUB, 8, 0, D(0), R(1), R(2), R(3));
    SP("neg w0, w1", NEG, 4, 0, D(0), R(1));
    SP("cset w0, hs", CSET, 4, A_CC_HS, D(0));
    /* each code by the flags it tests, from the architecture's table C1-1 */
    static const struct { unsigned cc; const char *want; uint8_t reads; } codes[A_NCC] = {
        {A_CC_EQ, "cset w0, eq", A_FZ}, {A_CC_NE, "cset w0, ne", A_FZ}, {A_CC_HS, "cset w0, hs", A_FC}, {A_CC_LO, "cset w0, lo", A_FC},
        {A_CC_MI, "cset w0, mi", A_FN}, {A_CC_PL, "cset w0, pl", A_FN}, {A_CC_VS, "cset w0, vs", A_FV}, {A_CC_VC, "cset w0, vc", A_FV},
        {A_CC_HI, "cset w0, hi", A_FC | A_FZ}, {A_CC_LS, "cset w0, ls", A_FC | A_FZ}, {A_CC_GE, "cset w0, ge", A_FN | A_FV},
        {A_CC_LT, "cset w0, lt", A_FN | A_FV}, {A_CC_GT, "cset w0, gt", A_FN | A_FZ | A_FV}, {A_CC_LE, "cset w0, le", A_FN | A_FZ | A_FV},
    };
    for (unsigned k = 0; k < A_NCC; k++) {
        spelled(c, __LINE__, codes[k].want, T_A64_CSET, 4, codes[k].cc, (const m_opnd[]){D(0)}, 1);
        CHECK(t_a64_target()->ccreads[codes[k].cc] == codes[k].reads);
    }
    SP("csel x0, x1, x2, le", CSEL, 8, A_CC_LE, D(0), R(1), R(2));
    SP("fmov s1, s2", FMOV, 4, 0, D(d1), R(d2));
    SP("mov v1.16b, v31.16b", FMOV, 16, 0, D(d1), R(d9));
    SP("ldr q31, [sp, #65520]", FMOV, 16, 0, D(d9), MEM(c, A_SP, N, 1, 65520, N));
    SP("stur d2, [x29, #-24]", FMOV, 8, 0, MEM(c, A_X29, N, 1, -24, N), R(d2));
    SP("fmov x1, d2", FMOVXG, 8, 0, D(1), R(d2));
    SP("fadd d1, d2, d31", FADD, 8, 0, D(d1), R(d2), R(d9));
    SP("fcmp s1, s2", FCMP, 4, 0, R(d1), R(d2));
    SP("fcvt d1, s2", FCVT, 8, 0, D(d1), R(d2));
    SP("fcvt s1, d2", FCVT, 4, 0, D(d1), R(d2));
    SP("fcvtzu x1, s2", FCVTZU_S, 8, 0, D(1), R(d2));
    SP("scvtf s1, x2", SCVTF_S, 8, 0, D(d1), R(2));
    SP("ucvtf d1, w2", UCVTF_D, 4, 0, D(d1), R(2));
    NO(FADD, 8, 0, D(d1), R(d2), R(1));
    SP("add v1.16b, v2.16b, v31.16b", VADD_B, 16, 0, D(d1), R(d2), R(d9));
    SP("cmhi v1.8h, v2.8h, v31.8h", CMHI_H, 16, 0, D(d1), R(d2), R(d9));
    SP("fsqrt v1.2d, v2.2d", VFSQRT_D, 16, 0, D(d1), R(d2));
    SP("bsl v1.16b, v2.16b, v31.16b", BSL, 16, 0, D(d1), R(d1), R(d2), R(d9));
    NO(BSL, 16, 0, D(d1), R(d2), R(d2), R(d9)); /* the mask is overwritten */
    SP("tbl v1.16b, {v2.16b}, v31.16b", TBL, 16, 0, D(d1), R(d2), R(d9));
    SP("dup v1.8h, w2", DUP_H, 16, 0, D(d1), R(2));
    SP("dup v1.2d, x2", DUP_D, 16, 0, D(d1), R(2));
    SP("dup v1.4s, v2.s[3]", DUPV_S, 16, 0, D(d1), R(d2), m_imm(3));
    SP("umov w1, v2.b[15]", UMOV_B, 4, 0, D(1), R(d2), m_imm(15));
    SP("mov x1, v2.d[1]", UMOV_D, 8, 0, D(1), R(d2), m_imm(1));
    SP("mov s1, v2.s[2]", LANE_S, 16, 0, D(d1), R(d2), m_imm(2));
    SP("mov v1.h[7], w2", INS_H, 16, 0, D(d1), R(d1), R(2), m_imm(7));
    SP("mov v1.d[1], v2.d[0]", INSV_D, 16, 0, D(d1), R(d1), R(d2), m_imm(1));
    NO(INS_H, 16, 0, D(d1), R(d1), R(2), m_imm(8));
    NO(UMOV_D, 8, 0, D(1), R(d2), m_imm(-1));
    NO(INS_S, 16, 0, D(d1), R(d2), R(2), m_imm(0));
    SP("strb wzr, [x1, #3]", STZ, 1, 0, MEM(c, 1, N, 1, 3, N));
    SP("str xzr, [x1, x2, lsl #3]", STZ, 8, 0, MEM(c, 1, 2, 8, 0, N));
    SP("add x0, x1, x2, lsl #63", ADDSL, 8, 0, D(0), R(1), R(2), m_imm(63));
    SP("sub w0, w1, w2, lsl #4", SUBSL, 4, 0, D(0), R(1), R(2), m_imm(4));
    NO(ADDSL, 4, 0, D(0), R(1), R(2), m_imm(32));
    SP("ldarb w0, [x1]", LDAR, 1, 0, D(0), R(1));
    SP("ldar x0, [sp]", LDAR, 8, 0, D(0), R(A_SP));
    SP("stlrh w1, [x2]", STLR, 2, 0, R(1), R(2));
    SP("ldxr w0, [x1]\n\tadd w16, w0, w2\n\tstxr w17, w16, [x1]\n\tcbnz w17, .-12", RMW_ADD, 4, 0, D(0), R(1), R(2), m_imm(0));
    SP("ldaxrb w0, [x1]\n\torr w16, w0, w2\n\tstxrb w17, w16, [x1]\n\tcbnz w17, .-12", RMW_OR, 1, 0, D(0), R(1), R(2), m_imm(1));
    SP("ldxr x0, [x1]\n\tstlxr w17, x2, [x1]\n\tcbnz w17, .-8", RMW_XCHG, 8, 0, D(0), R(1), R(2), m_imm(2));
    SP("ldaxrh w0, [x1]\n\tcmp w0, w2\n\tb.ne .+12\n\tstlxrh w17, w3, [x1]\n\tcbnz w17, .-16", CAS, 2, 0, D(0), R(1), R(2), R(3), m_imm(3));
    NO(RMW_ADD, 4, 0, D(1), R(1), R(2), m_imm(0)); /* the address, or the value, lost at the first read */
    NO(RMW_XCHG, 4, 0, D(2), R(1), R(2), m_imm(0));
    NO(CAS, 4, 0, D(3), R(1), R(2), R(3), m_imm(0));
    NO(RMW_ADD, 4, 0, D(0), R(1), R(16), m_imm(0)); /* the loop's own */
    NO(RMW_ADD, 4, 0, D(17), R(1), R(2), m_imm(0));
    NO(RMW_ADD, 4, 0, D(0), R(1), R(2), m_imm(4));
    spelled(c, __LINE__, "dmb ish", T_A64_DMB, 0, 0, nullptr, 0);
    spelled(c, __LINE__, "dmb ishld", T_A64_DMBLD, 0, 0, nullptr, 0);
    SP("bl lw_ext", BL, 0, 0, m_symop(c->ext));
    SP("bl \"x1\"", BL, 0, 0, m_symop(c->xname));
    SP("blr x9", BLR, 0, 0, R(9));
    {
        uint32_t v = N;
        OK(m_vreg_new(c->m, c->f, M_RC_INT, 8, &v));
        NO(MOV, 8, 0, D(0), m_use(v, M_C_REG));
        uint32_t sl = N, k = N;
        OK(m_slot_new(c->m, c->f, 8, 8, &sl));
        m_mem x = {.base = N, .index = N, .scale = 1, .sym = N, .slot = sl};
        OK(m_mem_new(c->m, c->f, &x, &k));
        NO(MOV, 8, 0, D(0), m_memop(k));
    }
    static const struct { const char *name, *want; } names[] = {
        {"main", "main"}, {"x30", "\"x30\""}, {"x31y", "x31y"}, {"W7", "\"W7\""}, {"sp", "\"sp\""}, {"lr", "\"lr\""},
        {"spx", "spx"}, {"a b", "\"a b\""}, {"v0", "\"v0\""}, {"x", "x"}, {"lsl", "lsl"}, {"WZR", "\"WZR\""}, {"ip", "ip"},
    };
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) {
        g_memsink t;
        g_memsink_init(&t, c->a);
        t_a64_put_sym(&t.sink, names[k].name, (uint32_t)strlen(names[k].name));
        CHECK(t.len == strlen(names[k].want) && memcmp(t.data, names[k].want, t.len) == 0);
    }
}

/* ---- immediates --------------------------------------------------------------------------- */

static int cmp64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* Every logical immediate, made from its definition (element, length of the run, turn), must be
 * taken; everything one bit away from one, and a run of random numbers, exactly when it is in the
 * list. */
static void test_logic_imm(void) {
    static uint64_t all[8192];
    size_t n = 0;
    for (unsigned e = 2; e <= 64; e *= 2)
        for (unsigned len = 1; len < e; len++)
            for (unsigned rot = 0; rot < e; rot++) {
                uint64_t v = 0;
                for (unsigned b = 0; b < 64; b++)
                    if ((b + rot) % e < len) v |= 1ull << b;
                all[n++] = v;
            }
    CHECK(n == 5334); /* the architecture's number of them */
    qsort(all, n, sizeof all[0], cmp64);
    uint64_t z = 88172645463325252ull;
    size_t taken = 0;
    for (size_t k = 0; k < n; k++) {
        if (k && all[k] == all[k - 1]) CHECK(!"a value twice in the list");
        taken += t_a64_logic_imm(all[k], 8);
        for (unsigned b = 0; b < 64; b++) {
            uint64_t v = all[k] ^ 1ull << b;
            bool in = bsearch(&v, all, n, sizeof all[0], cmp64) != nullptr;
            if (t_a64_logic_imm(v, 8) != in) CHECK(!"a value one bit away read wrong");
            uint64_t lo = (uint32_t)v, twice = lo | lo << 32;
            in = bsearch(&twice, all, n, sizeof all[0], cmp64) != nullptr;
            if (t_a64_logic_imm(v, 4) != in) CHECK(!"a value at 4 bytes read wrong");
        }
        z ^= z << 13, z ^= z >> 7, z ^= z << 17;
        CHECK(t_a64_logic_imm(z, 8) == (bsearch(&z, all, n, sizeof all[0], cmp64) != nullptr));
    }
    CHECK(taken == n);
    CHECK(!t_a64_logic_imm(0, 8) && !t_a64_logic_imm(~0ull, 8) && !t_a64_logic_imm(0, 4) && !t_a64_logic_imm(0xffffffff, 4));
}

/* ---- every form of every row --------------------------------------------------------------- */

static const unsigned ints[] = {0, 1, 7, 9, 15, 16, 17, 19, 28, 29, 30};
static const unsigned vs[] = {A_V0, A_V0 + 7, A_V8, A_V15, A_V16, A_V31};
#define LEN(a) (sizeof(a) / sizeof((a)[0]))

/* The lanes an instruction with a lane number chooses from, or 0. */
static unsigned lanes_of(unsigned op) {
    switch (op) {
    case T_A64_UMOV_B: case T_A64_INS_B: return 16;
    case T_A64_UMOV_H: case T_A64_INS_H: return 8;
    case T_A64_UMOV_S: case T_A64_INS_S: case T_A64_INSV_S: case T_A64_DUPV_S: case T_A64_LANE_S: return 4;
    case T_A64_UMOV_D: case T_A64_INS_D: case T_A64_INSV_D: case T_A64_DUPV_D: case T_A64_LANE_D: return 2;
    default: return 0;
    }
}

static bool loops(unsigned op) { return op >= T_A64_RMW_ADD && op <= T_A64_CAS; }

static int64_t immediate(unsigned op, unsigned w, unsigned n) {
    static const int64_t arith[] = {0, 1, 4095, 4096, 0xfff000};
    static const int64_t logic[] = {1, 0xff, -16, 0x55555555, 0x7ffffffe};
    static const int64_t logic8[] = {1, 0xff, -16, 0x5555555555555555, 0x00ffffffffffff00};
    static const int64_t any[] = {0, 1, -1, 0x12345678, -0x7fffffffffffffff - 1, 0x00ff00000000ff00};
    if (lanes_of(op)) return n % lanes_of(op);
    if (loops(op)) return n % 4;
    if (op == T_A64_MOVI) return any[n % LEN(any)];
    if (op == T_A64_AND || op == T_A64_ORR || op == T_A64_EOR || op == T_A64_TST) return (w == 8 ? logic8 : logic)[n % 5];
    if (op == T_A64_LSL || op == T_A64_LSR || op == T_A64_ASR || op == T_A64_ROR || op == T_A64_EXTR || op == T_A64_ADDSL || op == T_A64_SUBSL)
        return n % 3 == 0 ? 1 : n % 3 == 1 ? 8 * w - 1 : 13;
    if (op == T_A64_UBFX) return n % 3 == 0 ? 1 : n % 3 == 1 ? 4 * w - 1 : 13; /* both of them */
    return arith[n % LEN(arith)];
}

static m_opnd memory(ctx *c, unsigned op, unsigned size, unsigned n) {
    if (op == T_A64_LEA) {
        switch (n % 6) {
        case 0: return MEM(c, A_SP, N, 1, 48, N);
        case 1: return MEM(c, 29, N, 1, -4095, N);
        case 2: return MEM(c, 3, 4, 8, 0, N);
        case 3: return MEM(c, A_SP, 17, 1, 0, N);
        case 4: return MEM(c, N, N, 1, 16, c->data);
        default: return MEM(c, N, N, 1, 0, c->ext);
        }
    }
    switch (n % 6) {
    case 0: return MEM(c, 0, N, 1, 0, N);
    case 1: return MEM(c, A_SP, N, 1, (int32_t)(4095 * size), N);
    case 2: return MEM(c, 29, N, 1, -256, N);
    case 3: return MEM(c, 28, 17, size, 0, N);
    case 4: return MEM(c, A_SP, 9, 1, 0, N);
    default: return MEM(c, 17, N, 1, 255, N);
    }
}

static void put_form(ctx *c, g_sink *o, unsigned op, unsigned w, unsigned cc, const m_opnd *ops, uint32_t n) {
    const char *t = text(c, op, w, cc, ops, n);
    CHECK(t != nullptr);
    if (!t) return;
    g_put(o, "\t");
    g_put(o, t);
    g_put(o, "\n");
    c->forms++;
}

static void forms(ctx *c, g_sink *o) {
    const m_target *t = t_a64_target();
    g_put(o, "\t.text\n.L3_0:\n");
    test_pairs(c, o); /* first: tbz does not reach far */
    for (unsigned op = M_OP_TARGET; op < T_A64_END; op++) {
        const m_instdesc *d = m_desc(t, op);
        CHECK(d != nullptr);
        for (unsigned lg = 0; lg < 5; lg++) {
            unsigned w = 1u << lg;
            if (d->widths ? !(d->widths & w) : lg != 0) continue;
            unsigned width = d->widths ? w : 0;
            unsigned size = op == T_A64_LDSB ? 1 : op == T_A64_LDSH ? 2 : op == T_A64_LDSW ? 4 : w;
            for (unsigned cc = 0; cc < (d->flags & M_IF_CC ? (unsigned)A_NCC : 1u); cc++)
                for (unsigned n = 0; n < (d->nops ? 66u : 1u); n++) {
                    m_opnd ops[5];
                    CHECK(d->nops <= LEN(ops));
                    unsigned nmem = 0;
                    for (unsigned k = 0; k < d->nops; k++) {
                        const m_opdesc *p = &d->ops[k];
                        unsigned other = p->kinds & ~(1u << M_OK_REG);
                        bool reg = (p->kinds & (1u << M_OK_REG)) && (!other || ((n / 6) >> k & 1));
                        if (reg) ops[k] = m_preg(p->cls == M_RC_FLOAT ? vs[(n + 5 * k) % LEN(vs)] : ints[(n + 3 * k) % LEN(ints)], (m_role)p->role);
                        else if (p->kinds & (1u << M_OK_MEM)) ops[k] = memory(c, op, size, n + k), nmem++;
                        else if (p->kinds & (1u << M_OK_IMM)) ops[k] = m_imm(immediate(op, w, n));
                        else if (p->kinds & (1u << M_OK_BLOCK)) ops[k] = m_blockop(0, N, 0);
                        else ops[k] = m_symop(n % 3 == 0 ? c->ext : n % 3 == 1 ? c->data : c->xname);
                    }
                    if (nmem > 1) continue;
                    static const unsigned own[] = {0, 1, 7, 9, 15, 19, 28, 30}; /* not x16, x17; no two alike */
                    for (unsigned k = 0; loops(op) && k + 1 < d->nops; k++) ops[k].reg = own[(n + 3 * k) % LEN(own)];
                    if (d->nops && d->ops[0].reuse != M_P_NONE) ops[d->ops[0].reuse] = R(ops[0].reg);
                    put_form(c, o, op, width, cc, ops, d->nops);
                }
        }
    }
    g_put(o, "\t.data\nlw_data:\n\t.zero 64\n");
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: a64_test OUT.s\n");
        return 2;
    }
    const m_target *t = t_a64_target();
    CHECK(t->npregs == A_NPREGS && t->ncc == A_NCC && A_NPREGS == 64);
    for (unsigned cc = 0; cc < A_NCC; cc++) CHECK(t->ccreads[cc] == t->ccreads[cc ^ 1]); /* beside its opposite */
    m_mod m;
    OK(m_mod_init(&m, t));
    g_arena a;
    g_arena_init(&a, 0);
    ctx c = {.m = &m, .a = &a};
    uint32_t fn;
    OK(m_mod_sym(&m, "lw_data", 7, M_SK_DATA, &c.data));
    OK(m_mod_sym(&m, "lw_ext", 6, M_SK_EXTERN, &c.ext));
    OK(m_mod_sym(&m, "x1", 2, M_SK_EXTERN, &c.xname));
    OK(m_mod_sym(&m, "f", 1, M_SK_FUNC, &fn));
    OK(m_func_new(&m, fn, &c.f));
    test_spelled(&c);
    test_logic_imm();
    g_memsink s;
    g_memsink_init(&s, &a);
    forms(&c, &s.sink);
    OK(g_sink_err(&s.sink));
    FILE *out = fopen(argv[1], "w");
    if (!out || fwrite(s.data, 1, s.len, out) != s.len || fclose(out) != 0) {
        fprintf(stderr, "a64_test: cannot write %s\n", argv[1]);
        return 2;
    }
    printf("a64_test: %u rows, %ld forms written\n", (unsigned)(T_A64_END - M_OP_TARGET), c.forms);
    printf("a64_test: %d checks, %d failures\n", checks, failures);
    m_mod_free(&m);
    g_arena_free(&a);
    return failures != 0;
}
