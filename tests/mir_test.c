/* mir_test.c - M-IR data, text and verifier, on a toy target that is no real machine.
 *
 *   mir_test GOLDEN            the twelve hand-built functions verify and print as GOLDEN;
 *                              each verifier rule has a rejection test with its message;
 *                              randomly broken functions are reported, never crash the
 *                              verifier (LOWEND_FUZZ_COUNT, default 20000)
 *   mir_test --update GOLDEN   writes GOLDEN from the twelve functions
 *
 * The toy target is defined here, so M-IR is shown to need nothing of a real target.
 */
#include "m_ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c)                                                                            \
    do {                                                                                    \
        checks++;                                                                           \
        if (!(c)) {                                                                         \
            failures++;                                                                     \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
        }                                                                                   \
    } while (0)
#define OK(e) CHECK((e) == G_OK)

/* ---- the toy target -------------------------------------------------------------------- */

enum { R0, R1, R2, R3, SP, F0, F1, NPREGS };
static const m_pregdesc pregs[] = {
    {"r0", M_RC_INT, 0}, {"r1", M_RC_INT, 0}, {"r2", M_RC_INT, 0}, {"r3", M_RC_INT, M_PR_CALLEE_SAVED},
    {"sp", M_RC_INT, M_PR_RESERVED}, {"f0", M_RC_FLOAT, 0}, {"f1", M_RC_FLOAT, 0},
};
static const char *const ccs[] = {"eq", "ne", "lt"};
enum { FZ = 1, FN = 2, FC = 4 }; /* the toy's flag bits */
static const uint8_t ccreads[] = {FZ, FZ, FN};

#define BIT(k) (1u << (k))
#define R_ BIT(M_OK_REG)
#define I_ BIT(M_OK_IMM)
#define M_ BIT(M_OK_MEM)
#define B_ BIT(M_OK_BLOCK)
#define S_ BIT(M_OK_SYM)
#define DEF(c) {R_, M_DEF, c, M_P_NONE, M_P_NONE}
#define DEFM(c) {R_ | M_, M_DEF, c, M_P_NONE, M_P_NONE}
#define DEF2(c) {R_, M_DEF, c, M_P_NONE, 1} /* two-address: takes operand 1's register */
#define USE(k, c) {k, M_USE, c, M_P_NONE, M_P_NONE}
#define W48 (BIT(2) | BIT(3))

static const m_opdesc o_mov[] = {DEFM(M_RC_INT), USE(R_ | I_ | M_, M_RC_INT)};
static const m_opdesc o_add[] = {DEF2(M_RC_INT), USE(R_, M_RC_INT), USE(R_ | I_ | M_, M_RC_INT)};
static const m_opdesc o_sub3[] = {DEF(M_RC_INT), USE(R_, M_RC_INT), USE(R_ | I_, M_RC_INT)};
static const m_opdesc o_cmp[] = {USE(R_ | M_, M_RC_INT), USE(R_ | I_ | M_, M_RC_INT)};
static const m_opdesc o_blk2[] = {USE(B_, M_RC_INT), USE(B_, M_RC_INT)};
static const m_opdesc o_blk[] = {USE(B_, M_RC_INT)};
static const m_opdesc o_sym[] = {USE(S_, M_RC_INT)};
static const m_opdesc o_ld[] = {DEF(M_RC_INT), USE(M_, M_RC_INT)};
static const m_opdesc o_st[] = {USE(M_, M_RC_INT), USE(R_, M_RC_INT)};
static const m_opdesc o_shl[] = {DEF2(M_RC_INT), USE(R_, M_RC_INT), {R_, M_USE, M_RC_INT, R1, M_P_NONE}};
static const m_opdesc o_fadd[] = {DEF(M_RC_FLOAT), USE(R_, M_RC_FLOAT), USE(R_, M_RC_FLOAT)};
static const m_opdesc o_set[] = {DEF(M_RC_INT)};

enum { MOV = M_OP_TARGET, ADD, CMP, BR, JMP, RET, CALL, LD, ST, SHL, FADD, SET, LEA, SUB3, MUL, JMP2 };
static const m_instdesc insts[] = {
    {"mov", 2, W48, M_IF_MOVE, M_FL_NONE, 0, 0, o_mov, 0},
    {"add", 3, W48, 0, M_FL_WRITES, FZ | FN | FC, 0, o_add, 0},
    {"cmp", 2, W48, 0, M_FL_WRITES, FZ | FN | FC, 0, o_cmp, 0},
    {"br", 1, 0, M_IF_COND | M_IF_CC, M_FL_READS, 0, 0, o_blk, 0},
    {"jmp", 1, 0, M_IF_TERM | M_IF_JUMP, M_FL_NONE, 0, 0, o_blk, 0},
    {"ret", 0, 0, M_IF_TERM | M_IF_RET, M_FL_NONE, 0, 0, nullptr, 0},
    {"call", 1, 0, M_IF_CALL, M_FL_CLOBBERS, 0, 0, o_sym, BIT(R0) | BIT(R1) | BIT(R2) | BIT(F0) | BIT(F1)},
    {"ld", 2, W48, 0, M_FL_NONE, 0, 0, o_ld, 0},
    {"st", 2, W48, 0, M_FL_NONE, 0, 0, o_st, 0},
    {"shl", 3, W48, 0, M_FL_CLOBBERS, 0, 0, o_shl, 0},
    {"fadd", 3, BIT(3), 0, M_FL_NONE, 0, 0, o_fadd, 0},
    {"set", 1, BIT(0), M_IF_CC, M_FL_READS, 0, 0, o_set, 0},
    {"lea", 2, BIT(3), 0, M_FL_NONE, 0, 0, o_ld, 0},
    {"sub3", 3, W48, 0, M_FL_WRITES, FZ | FN | FC, 0, o_sub3, 0},
    {"mul", 3, W48, 0, M_FL_WRITES, FC, 0, o_add, 0}, /* defines only the carry */
    {"jmp2", 2, 0, M_IF_TERM | M_IF_JUMP, M_FL_NONE, 0, 0, o_blk2, 0},
};
static const m_target toy = {"toy", NPREGS, pregs, sizeof insts / sizeof insts[0], insts, 3, ccs, ccreads, 1, 0};

/* ---- building helpers ------------------------------------------------------------------ */

typedef struct {
    m_mod *m;
    m_func *f;
    uint32_t b; /* the current block */
} bld;

static uint32_t vr(bld *x, m_rclass c, unsigned w) {
    uint32_t v = M_NONE;
    OK(m_vreg_new(x->m, x->f, c, w, &v));
    return v;
}
static uint32_t blk(bld *x) {
    uint32_t b = M_NONE;
    OK(m_block_new(x->m, x->f, &b));
    return b;
}
static void emit(bld *x, unsigned op, unsigned w, unsigned cc, const m_opnd *ops, uint32_t n) {
    OK(m_emit(x->m, x->f, x->b, op, w, cc, ops, n, M_NONE, nullptr));
}
#define E(x, op, w, cc, ...)                                                                \
    do {                                                                                    \
        m_opnd ops_[] = {__VA_ARGS__};                                                      \
        emit(x, op, w, cc, ops_, sizeof ops_ / sizeof ops_[0]);                             \
    } while (0)
#define E0(x, op) emit(x, op, 0, 0, nullptr, 0)
static uint32_t vals(bld *x, const uint32_t *v, uint32_t n) {
    uint32_t first = M_NONE;
    OK(m_values(x->m, x->f, v, n, &first));
    return first;
}
static m_opnd to(bld *x, uint32_t b, const uint32_t *v, uint32_t n) { return m_blockop(b, n ? vals(x, v, n) : M_NONE, n); }
static uint32_t mem(bld *x, m_mem mm) {
    uint32_t i = M_NONE;
    OK(m_mem_new(x->m, x->f, &mm, &i));
    return i;
}
static m_mem mref(uint32_t base, uint32_t index, unsigned scale, int32_t disp) {
    return (m_mem){base, index, 0, 0, (uint8_t)scale, 0, disp, M_NONE, M_NONE};
}
static uint32_t sym(m_mod *m, const char *name, m_symkind k) {
    uint32_t s = M_NONE;
    OK(m_mod_sym(m, name, strlen(name), k, &s));
    return s;
}
static bld start(m_mod *m, const char *name) {
    bld x = {m, nullptr, 0};
    OK(m_func_new(m, sym(m, name, M_SK_FUNC), &x.f));
    x.b = x.f->entry;
    return x;
}

/* ---- the twelve functions --------------------------------------------------------------- */

/* 1: nothing but a return */
static void f_ret(m_mod *m) {
    bld x = start(m, "ret");
    E0(&x, RET);
}

/* 2: arguments, an add that reuses its first operand, the result returned in r0 */
static void f_add(m_mod *m) {
    bld x = start(m, "add");
    uint32_t a = vr(&x, M_RC_INT, 8), b = vr(&x, M_RC_INT, 8), c = vr(&x, M_RC_INT, 8);
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0), m_fixed(m_def(b, M_C_ANY), R1));
    E(&x, ADD, 8, 0, m_reuse(m_def(c, M_C_REG), 1), m_use(a, M_C_REG), m_use(b, M_C_ANY));
    E(&x, RET, 0, 0, m_fixed(m_use(c, M_C_REG), R0));
}

/* 3: if/else joining in a block that takes the chosen value */
static void f_diamond(m_mod *m) {
    bld x = start(m, "diamond");
    uint32_t a = vr(&x, M_RC_INT, 8), fl = vr(&x, M_RC_FLAGS, 0);
    uint32_t t = blk(&x), e = blk(&x), j = blk(&x);
    uint32_t p = vr(&x, M_RC_INT, 8);
    OK(m_block_param(m, x.f, j, p));
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(&x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(10), m_flags_def(fl));
    E(&x, BR, 0, 2, m_blockop(t, M_NONE, 0), m_flags_use(fl));
    E(&x, JMP, 0, 0, m_blockop(e, M_NONE, 0));
    x.b = t;
    m_func_block(x.f, t)->cold = true; /* printed "b1: cold" */
    uint32_t one = vr(&x, M_RC_INT, 8);
    E(&x, MOV, 8, 0, m_def(one, M_C_ANY), m_imm(1));
    E(&x, JMP, 0, 0, to(&x, j, &one, 1));
    x.b = e;
    E(&x, JMP, 0, 0, to(&x, j, &a, 1));
    x.b = j;
    E(&x, MOV, 8, 0, m_preg(R0, M_DEF), m_use(p, M_C_ANY));
    E0(&x, RET);
}

/* 4: a counting loop: the header takes the counter, the back edge passes the next one */
static void f_loop(m_mod *m) {
    bld x = start(m, "loop");
    uint32_t n = vr(&x, M_RC_INT, 8), zero = vr(&x, M_RC_INT, 8);
    uint32_t head = blk(&x), body = blk(&x), out = blk(&x);
    uint32_t i = vr(&x, M_RC_INT, 8);
    OK(m_block_param(m, x.f, head, i));
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(n, M_C_ANY), R0));
    E(&x, MOV, 8, 0, m_def(zero, M_C_ANY), m_imm(0));
    E(&x, JMP, 0, 0, to(&x, head, &zero, 1));
    x.b = head;
    uint32_t fl = vr(&x, M_RC_FLAGS, 0);
    E(&x, CMP, 8, 0, m_use(i, M_C_REG), m_use(n, M_C_ANY), m_flags_def(fl));
    E(&x, BR, 0, 2, m_blockop(body, M_NONE, 0), m_flags_use(fl));
    E(&x, JMP, 0, 0, m_blockop(out, M_NONE, 0));
    x.b = body;
    uint32_t i2 = vr(&x, M_RC_INT, 8);
    E(&x, ADD, 8, 0, m_reuse(m_def(i2, M_C_REG), 1), m_use(i, M_C_REG), m_imm(1));
    E(&x, JMP, 0, 0, to(&x, head, &i2, 1));
    x.b = out;
    E(&x, MOV, 8, 0, m_preg(R0, M_DEF), m_use(i, M_C_ANY));
    E0(&x, RET);
}

/* 5: memory: a slot, base + index * scale, a pc-relative symbol, lea */
static void f_mem(m_mod *m) {
    bld x = start(m, "mem");
    uint32_t d = sym(m, "table", M_SK_DATA);
    uint32_t s = M_NONE;
    OK(m_slot_new(m, x.f, 16, 8, &s));
    uint32_t in = M_NONE, out = M_NONE; /* the argument areas: one of each kind */
    OK(m_slot_args(m, x.f, M_SLOT_ARGS_IN, 16, &in));
    OK(m_slot_args(m, x.f, M_SLOT_ARGS_OUT, 8, &out));
    uint32_t p = vr(&x, M_RC_INT, 8), k = vr(&x, M_RC_INT, 8), a = vr(&x, M_RC_INT, 8), b = vr(&x, M_RC_INT, 4),
             q = vr(&x, M_RC_INT, 8);
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(p, M_C_ANY), R0), m_fixed(m_def(k, M_C_ANY), R1));
    E(&x, LD, 8, 0, m_def(a, M_C_REG), m_memop(mem(&x, mref(p, k, 8, 16))));
    m_mem sm = mref(M_NONE, M_NONE, 1, 8);
    sm.slot = s;
    E(&x, ST, 8, 0, m_memop(mem(&x, sm)), m_use(a, M_C_REG));
    m_mem dm = mref(M_NONE, M_NONE, 1, -4);
    dm.sym = d;
    E(&x, LD, 4, 0, m_def(b, M_C_REG), m_memop(mem(&x, dm)));
    E(&x, LEA, 8, 0, m_def(q, M_C_REG), m_memop(mem(&x, sm)));
    E(&x, MOV, 8, 0, m_preg(R0, M_DEF), m_use(q, M_C_ANY));
    E0(&x, RET);
}

/* 6: a call: arguments fixed to r0 and r1, the result in r0, the rest clobbered */
static void f_call(m_mod *m) {
    bld x = start(m, "call");
    uint32_t g = sym(m, "g", M_SK_EXTERN);
    uint32_t a = vr(&x, M_RC_INT, 8), r = vr(&x, M_RC_INT, 8), keep = vr(&x, M_RC_INT, 8);
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(&x, MOV, 8, 0, m_def(keep, M_C_ANY), m_use(a, M_C_REG));
    E(&x, CALL, 0, 0, m_symop(g), m_fixed(m_use(a, M_C_ANY), R0), m_fixed(m_use(keep, M_C_ANY), R1),
      m_fixed(m_def(r, M_C_ANY), R0));
    uint32_t s = vr(&x, M_RC_INT, 8);
    E(&x, ADD, 8, 0, m_reuse(m_def(s, M_C_REG), 1), m_use(r, M_C_REG), m_use(keep, M_C_STACK));
    E(&x, MOV, 8, 0, m_preg(R0, M_DEF), m_use(s, M_C_ANY));
    E0(&x, RET);
}

/* 7: a shift whose count must be in r1 */
static void f_shift(m_mod *m) {
    bld x = start(m, "shift");
    uint32_t a = vr(&x, M_RC_INT, 4), c = vr(&x, M_RC_INT, 4), r = vr(&x, M_RC_INT, 4);
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0), m_fixed(m_def(c, M_C_ANY), R2));
    E(&x, SHL, 4, 0, m_reuse(m_def(r, M_C_REG), 1), m_use(a, M_C_REG), m_fixed(m_use(c, M_C_ANY), R1));
    E(&x, MOV, 4, 0, m_preg(R0, M_DEF), m_use(r, M_C_ANY));
    E0(&x, RET);
}

/* 8: floats in their own class */
static void f_float(m_mod *m) {
    bld x = start(m, "fsum");
    uint32_t a = vr(&x, M_RC_FLOAT, 8), b = vr(&x, M_RC_FLOAT, 8), c = vr(&x, M_RC_FLOAT, 8);
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), F0), m_fixed(m_def(b, M_C_ANY), F1));
    E(&x, FADD, 8, 0, m_def(c, M_C_REG), m_use(a, M_C_REG), m_use(b, M_C_REG));
    E(&x, FADD, 8, 0, m_preg(F0, M_DEF), m_use(c, M_C_REG), m_use(c, M_C_REG));
    E0(&x, RET);
}

/* 9: one flags value read twice: by set and by the branch; a mov in between keeps it */
static void f_flags(m_mod *m) {
    bld x = start(m, "flags");
    uint32_t a = vr(&x, M_RC_INT, 8), fl = vr(&x, M_RC_FLAGS, 0), s = vr(&x, M_RC_INT, 1), c = vr(&x, M_RC_INT, 8);
    uint32_t y = blk(&x), n = blk(&x);
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(&x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(&x, SET, 1, 0, m_def(s, M_C_REG), m_flags_use(fl));
    E(&x, MOV, 8, 0, m_def(c, M_C_ANY), m_use(a, M_C_REG));
    E(&x, BR, 0, 1, m_blockop(y, M_NONE, 0), m_flags_use(fl));
    E(&x, JMP, 0, 0, m_blockop(n, M_NONE, 0));
    x.b = y;
    E(&x, MOV, 8, 0, m_preg(R0, M_DEF), m_use(c, M_C_ANY));
    E0(&x, RET);
    x.b = n;
    E(&x, MOV, 8, 0, m_preg(R0, M_DEF), m_imm(0));
    E0(&x, RET);
}

/* 10: two jumps into one join, from the two arms of a branch (each arm its own block) */
static void f_join(m_mod *m) {
    bld x = start(m, "join");
    uint32_t a = vr(&x, M_RC_INT, 8), b = vr(&x, M_RC_INT, 8), fl = vr(&x, M_RC_FLAGS, 0);
    uint32_t l = blk(&x), r = blk(&x), j = blk(&x);
    uint32_t p = vr(&x, M_RC_INT, 8), q = vr(&x, M_RC_INT, 8);
    OK(m_block_param(m, x.f, j, p));
    OK(m_block_param(m, x.f, j, q));
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0), m_fixed(m_def(b, M_C_ANY), R1));
    E(&x, CMP, 8, 0, m_use(a, M_C_REG), m_use(b, M_C_ANY), m_flags_def(fl));
    E(&x, BR, 0, 2, m_blockop(l, M_NONE, 0), m_flags_use(fl));
    E(&x, JMP, 0, 0, m_blockop(r, M_NONE, 0));
    x.b = l;
    uint32_t ab[] = {a, b};
    E(&x, JMP, 0, 0, to(&x, j, ab, 2));
    x.b = r;
    uint32_t ba[] = {b, a}; /* swapped: a parallel move with a cycle */
    E(&x, JMP, 0, 0, to(&x, j, ba, 2));
    x.b = j;
    uint32_t d = vr(&x, M_RC_INT, 8);
    E(&x, ADD, 8, 0, m_reuse(m_def(d, M_C_REG), 1), m_use(p, M_C_REG), m_use(q, M_C_ANY));
    E(&x, MOV, 8, 0, m_preg(R0, M_DEF), m_use(d, M_C_ANY));
    E0(&x, RET);
}

/* 11: an early def (written before the late use is read) and a late use */
static void f_when(m_mod *m) {
    bld x = start(m, "when");
    uint32_t a = vr(&x, M_RC_INT, 8), b = vr(&x, M_RC_INT, 8), c = vr(&x, M_RC_INT, 8);
    E(&x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0), m_fixed(m_def(b, M_C_ANY), R1));
    m_opnd d = m_def(c, M_C_REG);
    d.when = M_EARLY;
    m_opnd u = m_use(b, M_C_REG);
    u.when = M_LATE;
    E(&x, SUB3, 8, 0, d, m_use(a, M_C_REG), u);
    E(&x, MOV, 8, 0, m_preg(R0, M_DEF), m_use(c, M_C_ANY));
    E0(&x, RET);
}

/* 12: an allocated function: physical registers only */
static void f_alloc(m_mod *m) {
    bld x = start(m, "allocated");
    uint32_t fl = vr(&x, M_RC_FLAGS, 0);
    uint32_t t = blk(&x), e = blk(&x);
    E(&x, ADD, 8, 0, m_preg(R0, M_DEF), m_preg(R0, M_USE), m_preg(R1, M_USE));
    E(&x, CMP, 8, 0, m_preg(R0, M_USE), m_imm(0), m_flags_def(fl));
    E(&x, BR, 0, 2, m_blockop(t, M_NONE, 0), m_flags_use(fl));
    E(&x, JMP, 0, 0, m_blockop(e, M_NONE, 0));
    x.b = t;
    E(&x, ST, 8, 0, m_memop(mem(&x, (m_mem){SP, M_NONE, 1, 0, 1, 0, 8, M_NONE, M_NONE})), m_preg(R0, M_USE));
    E(&x, JMP, 0, 0, m_blockop(e, M_NONE, 0));
    x.b = e;
    /* frame notes, one of each kind */
    E(&x, M_OP_CFI, 0, M_CFI_DEF_CFA, m_imm(SP), m_imm(8));
    E(&x, M_OP_CFI, 0, M_CFI_DEF_CFA_OFFSET, m_imm(16));
    E(&x, M_OP_CFI, 0, M_CFI_DEF_CFA_REGISTER, m_imm(R3));
    E(&x, M_OP_CFI, 0, M_CFI_OFFSET, m_imm(R3), m_imm(-16));
    emit(&x, M_OP_CFI, 0, M_CFI_REMEMBER, nullptr, 0);
    E0(&x, RET);
}

typedef void (*maker)(m_mod *);
static const maker makers[] = {f_ret, f_add, f_diamond, f_loop, f_mem, f_call, f_shift, f_float, f_flags, f_join, f_when, f_alloc};
#define NMAKERS (sizeof makers / sizeof makers[0])

static bool is_allocated(const m_mod *m, const m_func *f) { return strcmp(m_mod_symbol(m, f->sym)->name, "allocated") == 0; }

static void build_all(m_mod *m) {
    OK(m_mod_init(m, &toy));
    for (size_t k = 0; k < NMAKERS; k++) makers[k](m);
}

/* ---- rejections: one or more per rule --------------------------------------------------- */

typedef struct {
    m_vrule rule;
    const char *says; /* a piece of one of the reports */
    void (*make)(bld *x);
    bool allocated;
} reject;

static void r_ops_op(bld *x) { E0(x, M_OP_TARGET + 99); }
static void r_ops_width(bld *x) {
    uint32_t v = vr(x, M_RC_INT, 2);
    E(x, MOV, 2, 0, m_def(v, M_C_ANY), m_imm(1));
    E0(x, RET);
}
static void r_ops_count(bld *x) {
    uint32_t v = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(v, M_C_ANY));
    E0(x, RET);
}
static void r_ops_cc(bld *x) {
    uint32_t v = vr(x, M_RC_INT, 1), fl = vr(x, M_RC_FLAGS, 0), a = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, SET, 1, 7, m_def(v, M_C_REG), m_flags_use(fl));
    E0(x, RET);
}
static void r_ops_no_flags(bld *x) {
    uint32_t v = vr(x, M_RC_INT, 1);
    E(x, SET, 1, 0, m_def(v, M_C_REG));
    E0(x, RET);
}
static void r_kind_imm_def(bld *x) {
    uint32_t v = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(v, M_C_ANY), m_symop(0));
    E0(x, RET);
}
static void r_kind_class(bld *x) {
    uint32_t v = vr(x, M_RC_FLOAT, 8);
    E(x, MOV, 8, 0, m_def(v, M_C_ANY), m_imm(1));
    E0(x, RET);
}
static void r_kind_flags_read(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    uint32_t b = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(b, M_C_ANY), m_use(a, M_C_REG), m_flags_use(fl));
    E0(x, RET);
}
static void r_cons_fixed_class(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), F0));
    E0(x, RET);
}
static void r_cons_row_fixed(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 4), c = vr(x, M_RC_INT, 4), r = vr(x, M_RC_INT, 4);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0), m_fixed(m_def(c, M_C_ANY), R2));
    E(x, SHL, 4, 0, m_reuse(m_def(r, M_C_REG), 1), m_use(a, M_C_REG), m_use(c, M_C_ANY));
    E0(x, RET);
}
static void r_cons_reuse(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), c = vr(x, M_RC_INT, 8);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(x, ADD, 8, 0, m_reuse(m_def(c, M_C_REG), 0), m_use(a, M_C_REG), m_imm(2));
    E0(x, RET);
}
static void r_cons_call_extra(bld *x) {
    uint32_t g = sym(x->m, "g", M_SK_EXTERN), a = vr(x, M_RC_INT, 8);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(x, CALL, 0, 0, m_symop(g), m_use(a, M_C_ANY));
    E0(x, RET);
}
static void r_cons_must_reuse(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), c = vr(x, M_RC_INT, 8);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(x, ADD, 8, 0, m_def(c, M_C_REG), m_use(a, M_C_REG), m_imm(2));
    E0(x, RET);
}
static void r_cons_any_reg_only(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), c = vr(x, M_RC_INT, 8);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(x, LD, 8, 0, m_def(c, M_C_ANY), m_memop(mem(x, mref(a, M_NONE, 1, 0))));
    E0(x, RET);
}
static void r_cons_two_mem(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), c = vr(x, M_RC_INT, 8);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(x, MOV, 8, 0, m_def(c, M_C_ANY), m_use(a, M_C_ANY));
    E0(x, RET);
}
static void r_kind_ret_def(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8);
    E(x, RET, 0, 0, m_fixed(m_def(a, M_C_REG), R0));
}
static void r_edge_three(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), b1 = blk(x), b2 = blk(x), b3 = blk(x);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, BR, 0, 0, m_blockop(b1, M_NONE, 0), m_flags_use(fl));
    E(x, JMP2, 0, 0, m_blockop(b2, M_NONE, 0), m_blockop(b3, M_NONE, 0));
    uint32_t bs[] = {b1, b2, b3};
    for (int k = 0; k < 3; k++) {
        x->b = bs[k];
        E0(x, RET);
    }
}
static void r_flags_undefined(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), m = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), s = vr(x, M_RC_INT, 1);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(x, MUL, 8, 0, m_reuse(m_def(m, M_C_REG), 1), m_use(a, M_C_REG), m_use(a, M_C_ANY), m_flags_def(fl));
    E(x, SET, 1, 0, m_def(s, M_C_REG), m_flags_use(fl));
    E0(x, RET);
}
static void r_flags_param(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), j = blk(x), p = vr(x, M_RC_FLAGS, 0);
    OK(m_block_param(x->m, x->f, j, p));
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, JMP, 0, 0, to(x, j, &fl, 1));
    x->b = j;
    E0(x, RET);
}
static void r_phys_reuse(bld *x) {
    E(x, ADD, 8, 0, m_preg(R2, M_DEF), m_preg(R0, M_USE), m_preg(R1, M_USE));
    E0(x, RET);
}
static void r_phys_mem(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8);
    E(x, ST, 8, 0, m_memop(mem(x, mref(a, M_NONE, 1, 0))), m_preg(R0, M_USE));
    E0(x, RET);
}
static void r_term_none(bld *x) {
    uint32_t v = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(v, M_C_ANY), m_imm(1));
}
static void r_term_middle(bld *x) {
    E0(x, RET);
    E0(x, RET);
}
static void r_term_cond(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), t = blk(x);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, BR, 0, 0, m_blockop(t, M_NONE, 0), m_flags_use(fl));
    E0(x, RET);
    x->b = t;
    E0(x, RET);
}
static void r_edge_count(bld *x) {
    uint32_t j = blk(x), p = vr(x, M_RC_INT, 8);
    OK(m_block_param(x->m, x->f, j, p));
    E(x, JMP, 0, 0, m_blockop(j, M_NONE, 0));
    x->b = j;
    E0(x, RET);
}
static void r_edge_two_ways(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), t = blk(x), j = blk(x), p = vr(x, M_RC_INT, 8);
    OK(m_block_param(x->m, x->f, j, p));
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, BR, 0, 0, m_blockop(t, M_NONE, 0), m_flags_use(fl));
    E(x, JMP, 0, 0, to(x, j, &a, 1));
    x->b = t;
    E(x, JMP, 0, 0, to(x, j, &a, 1));
    x->b = j;
    E0(x, RET);
}
static void r_edge_class(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 4), j = blk(x), p = vr(x, M_RC_INT, 8);
    OK(m_block_param(x->m, x->f, j, p));
    E(x, MOV, 4, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, JMP, 0, 0, to(x, j, &a, 1));
    x->b = j;
    E0(x, RET);
}
static void r_entry_target(bld *x) {
    uint32_t j = blk(x);
    E(x, JMP, 0, 0, m_blockop(j, M_NONE, 0));
    x->b = j;
    E(x, JMP, 0, 0, m_blockop(x->f->entry, M_NONE, 0));
}
static void r_entry_args(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), b = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(b, M_C_ANY), m_imm(1));
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E0(x, RET);
}
static void r_reach(bld *x) {
    uint32_t lost = blk(x);
    E0(x, RET);
    x->b = lost;
    E0(x, RET);
}
static void r_ssa_twice(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(2));
    E0(x, RET);
}
static void r_ssa_never(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), b = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(b, M_C_ANY), m_use(a, M_C_REG));
    E0(x, RET);
}
static void r_dom_order(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), b = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(b, M_C_ANY), m_use(a, M_C_REG));
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E0(x, RET);
}
static void r_dom_arm(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), t = blk(x), j = blk(x), v = vr(x, M_RC_INT, 8),
             w = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, BR, 0, 0, m_blockop(t, M_NONE, 0), m_flags_use(fl));
    E(x, JMP, 0, 0, m_blockop(j, M_NONE, 0));
    x->b = t;
    E(x, MOV, 8, 0, m_def(v, M_C_ANY), m_imm(2));
    E(x, JMP, 0, 0, m_blockop(j, M_NONE, 0));
    x->b = j;
    E(x, MOV, 8, 0, m_def(w, M_C_ANY), m_use(v, M_C_REG));
    E0(x, RET);
}
static void r_flags_between(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), t = blk(x), b = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, ADD, 8, 0, m_reuse(m_def(b, M_C_REG), 1), m_use(a, M_C_REG), m_imm(1));
    E(x, BR, 0, 0, m_blockop(t, M_NONE, 0), m_flags_use(fl));
    E(x, JMP, 0, 0, m_blockop(t, M_NONE, 0));
    x->b = t;
    E0(x, RET);
}
static void r_flags_clobber(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), s = vr(x, M_RC_INT, 1), g = sym(x->m, "g", M_SK_EXTERN);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, CALL, 0, 0, m_symop(g));
    E(x, SET, 1, 0, m_def(s, M_C_REG), m_flags_use(fl));
    E0(x, RET);
}
static void r_flags_other_block(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), fl = vr(x, M_RC_FLAGS, 0), t = blk(x), s = vr(x, M_RC_INT, 1);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E(x, CMP, 8, 0, m_use(a, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, JMP, 0, 0, m_blockop(t, M_NONE, 0));
    x->b = t;
    E(x, SET, 1, 0, m_def(s, M_C_REG), m_flags_use(fl));
    E0(x, RET);
}
static void r_mem_scale(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), b = vr(x, M_RC_INT, 8);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), R0));
    E(x, LD, 8, 0, m_def(b, M_C_REG), m_memop(mem(x, mref(a, a, 3, 0))));
    E0(x, RET);
}
static void r_mem_float_base(bld *x) {
    uint32_t a = vr(x, M_RC_FLOAT, 8), b = vr(x, M_RC_INT, 8);
    E(x, M_OP_ARGS, 0, 0, m_fixed(m_def(a, M_C_ANY), F0));
    E(x, LD, 8, 0, m_def(b, M_C_REG), m_memop(mem(x, mref(a, M_NONE, 1, 0))));
    E0(x, RET);
}
static void r_mem_slot(bld *x) {
    uint32_t b = vr(x, M_RC_INT, 8);
    m_mem sm = mref(M_NONE, M_NONE, 1, 0);
    sm.slot = 5;
    E(x, LD, 8, 0, m_def(b, M_C_REG), m_memop(mem(x, sm)));
    E0(x, RET);
}
static void r_mem_slot_base(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8), b = vr(x, M_RC_INT, 8);
    m_mem sm = mref(a, M_NONE, 1, 0);
    OK(m_slot_new(x->m, x->f, 8, 8, &sm.slot));
    E(x, MOV, 8, 0, m_def(a, M_C_REG), m_imm(1));
    E(x, LD, 8, 0, m_def(b, M_C_REG), m_memop(mem(x, sm)));
    E0(x, RET);
}
static void r_mem_align(bld *x) {
    uint32_t s = M_NONE;
    OK(m_slot_new(x->m, x->f, 8, 3, &s));
    E0(x, RET);
}
static void r_slot_two_areas(bld *x) {
    uint32_t s = M_NONE;
    OK(m_slot_args(x->m, x->f, M_SLOT_ARGS_OUT, 8, &s));
    OK(m_slot_args(x->m, x->f, M_SLOT_ARGS_OUT, 16, &s));
    E0(x, RET);
}
static void r_slot_area_words(bld *x) {
    uint32_t s = M_NONE;
    OK(m_slot_args(x->m, x->f, M_SLOT_ARGS_IN, 12, &s));
    E0(x, RET);
}
static void r_slot_area_align(bld *x) {
    uint32_t s = M_NONE;
    OK(m_slot_args(x->m, x->f, M_SLOT_ARGS_IN, 8, &s));
    m_func_slot(x->f, s)->align = 16;
    E0(x, RET);
}
static void r_slot_kind(bld *x) {
    uint32_t s = M_NONE;
    OK(m_slot_new(x->m, x->f, 8, 8, &s));
    m_func_slot(x->f, s)->kind = M_SLOT_COUNT;
    E0(x, RET);
}
static void r_phys_virtual(bld *x) {
    uint32_t a = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(a, M_C_ANY), m_imm(1));
    E0(x, RET);
}
static void r_phys_params(bld *x) {
    uint32_t j = blk(x), p = vr(x, M_RC_INT, 8);
    OK(m_block_param(x->m, x->f, j, p));
    uint32_t q = vr(x, M_RC_INT, 8);
    E(x, MOV, 8, 0, m_def(q, M_C_ANY), m_imm(1));
    E(x, JMP, 0, 0, to(x, j, &q, 1));
    x->b = j;
    E0(x, RET);
}

static void r_cfi_kind(bld *x) {
    emit(x, M_OP_CFI, 0, M_CFI_COUNT, nullptr, 0);
    E0(x, RET);
}
static void r_cfi_count(bld *x) {
    E(x, M_OP_CFI, 0, M_CFI_OFFSET, m_imm(R1));
    E0(x, RET);
}
static void r_cfi_operand(bld *x) {
    E(x, M_OP_CFI, 0, M_CFI_DEF_CFA_OFFSET, m_preg(R1, M_USE));
    E0(x, RET);
}
static void r_cfi_reg(bld *x) {
    E(x, M_OP_CFI, 0, M_CFI_DEF_CFA_REGISTER, m_imm(NPREGS));
    E0(x, RET);
}

static const reject rejects[] = {
    {M_VR_OPS, "a frame note takes no width and one of the note kinds", r_cfi_kind, true},
    {M_VR_OPS, "a frame note of this kind takes 2 numbers", r_cfi_count, true},
    {M_VR_KIND, "operand 0 of a frame note is not a number", r_cfi_operand, true},
    {M_VR_KIND, "a frame note names no register of the target", r_cfi_reg, true},
    {M_VR_OPS, "op 115 is in no table row", r_ops_op, false},
    {M_VR_OPS, "width 16 is not one the row allows", r_ops_width, false},
    {M_VR_OPS, "1 operands, the row takes 2", r_ops_count, false},
    {M_VR_OPS, "condition code 7 does not fit", r_ops_cc, false},
    {M_VR_OPS, "the row reads flags, but no flags value is given", r_ops_no_flags, false},
    {M_VR_KIND, "operand 1 is of a kind the row does not take here", r_kind_imm_def, false},
    {M_VR_KIND, "operand 0 is float, the row wants int", r_kind_class, false},
    {M_VR_KIND, "operand 2 reads flags, which the row does not", r_kind_flags_read, false},
    {M_VR_CONS, "operand 0 is fixed to a register that is not of its class", r_cons_fixed_class, false},
    {M_VR_CONS, "operand 2 must be fixed to r1", r_cons_row_fixed, false},
    {M_VR_CONS, "operand 0 reuses operand 0, which is not a use of its class", r_cons_reuse, false},
    {M_VR_CONS, "operand 1 must be fixed to its register", r_cons_call_extra, false},
    {M_VR_CONS, "operand 0 must reuse operand 1", r_cons_must_reuse, false},
    {M_VR_CONS, "operand 0 may be left in memory (any), but the row takes a register here", r_cons_any_reg_only, false},
    {M_VR_EDGE, "the block has more than two successors", r_edge_three, false},
    {M_VR_CONS, "operands 0 and 1 may both be in memory, but the target takes at most 1", r_cons_two_mem, false},
    {M_VR_KIND, "operand 0 past the row of a return is not a use", r_kind_ret_def, false},
    {M_VR_FLAGS, "it reads flag bits the writer of v2 leaves undefined", r_flags_undefined, false},
    {M_VR_FLAGS, "parameter 0 is a flags value", r_flags_param, false},
    {M_VR_PHYS, "operand 0 is not the register of operand 1, which it reuses", r_phys_reuse, true},
    {M_VR_PHYS, "operand 0 addresses through a virtual register", r_phys_mem, true},
    {M_VR_TERM, "the block ends without a terminator", r_term_none, false},
    {M_VR_TERM, "a terminator stands before the end of its block", r_term_middle, false},
    {M_VR_TERM, "a conditional branch is not followed by a jump", r_term_cond, false},
    {M_VR_EDGE, "it passes 0 values to b1, which takes 1", r_edge_count, false},
    {M_VR_EDGE, "a branch out of a block with two ways passes values (to b2)", r_edge_two_ways, false},
    {M_VR_EDGE, "value 0 passed to b1 differs in class or width from the parameter", r_edge_class, false},
    {M_VR_ENTRY, "it branches to the entry block", r_entry_target, false},
    {M_VR_ENTRY, "args stands elsewhere than first in the entry block", r_entry_args, false},
    {M_VR_REACH, "b1: it cannot be reached from the entry", r_reach, false},
    {M_VR_SSA, "v0 is defined 2 times", r_ssa_twice, false},
    {M_VR_SSA, "v0 is defined 0 times", r_ssa_never, false},
    {M_VR_DOM, "register v0 is used where its definition does not dominate", r_dom_order, false},
    {M_VR_DOM, "b2.0 'mov': register v2 is used where its definition does not dominate", r_dom_arm, false},
    {M_VR_FLAGS, "it reads flags v1, which the flags register no longer holds here", r_flags_between, false},
    {M_VR_FLAGS, "b0.3 'set': it reads flags v1", r_flags_clobber, false},
    {M_VR_FLAGS, "b1.0 'set': it reads flags v1", r_flags_other_block, false},
    {M_VR_MEM, "scale 3 is not 1, 2, 4 or 8", r_mem_scale, false},
    {M_VR_MEM, "its base is float, not an integer register", r_mem_float_base, false},
    {M_VR_MEM, "slot 5 does not exist", r_mem_slot, false},
    {M_VR_MEM, "a slot reference takes no base register", r_mem_slot_base, false},
    {M_VR_MEM, "slot 0 has alignment 3, not a power of two", r_mem_align, false},
    {M_VR_MEM, "slot 1 is a second argument area of its kind", r_slot_two_areas, false},
    {M_VR_MEM, "slot 0, an argument area, is not 8-aligned whole words", r_slot_area_words, false},
    {M_VR_MEM, "slot 0, an argument area, is not 8-aligned whole words", r_slot_area_align, false},
    {M_VR_MEM, "slot 0 is of no kind", r_slot_kind, false},
    {M_VR_PHYS, "operand 0 is still virtual", r_phys_virtual, true},
    {M_VR_PHYS, "an allocated branch still passes values", r_phys_params, true},
    {M_VR_PHYS, "b1: an allocated block still takes parameters", r_phys_params, true},
};
#define NREJECTS (sizeof rejects / sizeof rejects[0])

static void test_rejects(void) {
    bool covered[M_VR_COUNT] = {false};
    for (size_t k = 0; k < NREJECTS; k++) {
        const reject *r = &rejects[k];
        m_mod m;
        OK(m_mod_init(&m, &toy));
        bld x = start(&m, "bad");
        r->make(&x);
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink d;
        g_memsink_init(&d, &a);
        m_vrule first = M_VR_COUNT;
        g_err e = m_verify_func(&m, x.f, r->allocated, &d.sink, &first);
        size_t n = d.len; /* the piece may stand in any report; the first rule must match */
        bool says = false;
        for (size_t i = 0; r->says[0] && i + strlen(r->says) <= n && !says; i++)
            says = memcmp(d.data + i, r->says, strlen(r->says)) == 0;
        CHECK(e == G_ERR_VERIFY);
        CHECK(first == r->rule);
        CHECK(says);
        if (e != G_ERR_VERIFY || first != r->rule || !says)
            fprintf(stderr, "mir_test: rejection %zu (%s, want \"%s\") gave: %.*s\n", k, m_vrule_name(r->rule), r->says,
                    (int)n, d.data ? d.data : "");
        covered[r->rule] = true;
        g_arena_free(&a);
        m_mod_free(&m);
    }
    for (unsigned r = 0; r < M_VR_COUNT; r++) {
        CHECK(covered[r]);
        if (!covered[r]) fprintf(stderr, "mir_test: no rejection test for rule %s\n", m_vrule_name((m_vrule)r));
    }
}

/* ---- the good functions, their text, and broken copies ---------------------------------- */

static bool text_of(const m_mod *m, g_arena *a, g_memsink *t) {
    g_memsink_init(t, a);
    return m_print_mod(m, &t->sink) == G_OK;
}

static void test_good(const char *golden, bool update) {
    m_mod m;
    build_all(&m);
    CHECK(m.funcs.len == NMAKERS);
    for (uint32_t k = 0; k < m.funcs.len; k++) {
        const m_func *f = m_mod_func(&m, k);
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink d;
        g_memsink_init(&d, &a);
        m_vrule first;
        g_err e = m_verify_func(&m, f, is_allocated(&m, f), &d.sink, &first);
        CHECK(e == G_OK);
        if (e != G_OK) fprintf(stderr, "mir_test: @%s does not verify:\n%.*s", m_mod_symbol(&m, f->sym)->name, (int)d.len, d.data);
        g_arena_free(&a);
    }
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink t;
    CHECK(text_of(&m, &a, &t));
    if (update) {
        FILE *fp = fopen(golden, "wb");
        CHECK(fp && fwrite(t.data, 1, t.len, fp) == t.len);
        if (fp) fclose(fp);
    } else {
        FILE *fp = fopen(golden, "rb");
        CHECK(fp != nullptr);
        char *buf = malloc(t.len + 2);
        size_t got = fp && buf ? fread(buf, 1, t.len + 1, fp) : 0;
        bool same = buf && got == t.len && memcmp(buf, t.data, t.len) == 0;
        CHECK(same);
        if (!same) fprintf(stderr, "mir_test: the text differs from %s (make golden-mir rewrites it):\n%.*s", golden, (int)t.len, t.data);
        free(buf);
        if (fp) fclose(fp);
    }
    /* two builds in one process give the same text */
    m_mod m2;
    build_all(&m2);
    g_memsink t2;
    CHECK(text_of(&m2, &a, &t2));
    CHECK(t2.len == t.len && memcmp(t2.data, t.data, t.len) == 0);
    m_mod_free(&m2);
    g_arena_free(&a);
    m_mod_free(&m);
}

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) {
    uint64_t z = (rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
static uint32_t wild(void) {
    static const uint32_t edge[] = {0, 1, 2, 3, 7, 15, 16, 17, 255, 0x7fffffff, 0xfffffffe, M_NONE};
    return rnd() % 3 ? edge[rnd() % (sizeof edge / sizeof edge[0])] : (uint32_t)rnd();
}

/* Breaks one field of a good function at random; the verifier must answer without crashing
 * (ASan watches). Fields that only the builder may set safely (array lengths) stay. */
static void test_fuzz(long count) {
    long reported = 0;
    for (long n = 0; n < count; n++) {
        m_mod m;
        build_all(&m);
        m_func *f = m_mod_func(&m, (uint32_t)(rnd() % m.funcs.len));
        for (int hits = 1 + (int)(rnd() % 3); hits > 0; hits--) {
            switch (rnd() % 12) {
            case 0: if (f->insts.len) m_func_inst(f, (uint32_t)(rnd() % f->insts.len))->op = (uint16_t)wild(); break;
            case 1: if (f->insts.len) m_func_inst(f, (uint32_t)(rnd() % f->insts.len))->next = wild(); break;
            case 2: if (f->insts.len) m_func_inst(f, (uint32_t)(rnd() % f->insts.len))->nops = wild(); break;
            case 3: if (f->opnds.len) m_func_opnd(f, (uint32_t)(rnd() % f->opnds.len))->reg = wild(); break;
            case 4: if (f->opnds.len) m_func_opnd(f, (uint32_t)(rnd() % f->opnds.len))->kind = (uint8_t)wild(); break;
            case 5: if (f->opnds.len) m_func_opnd(f, (uint32_t)(rnd() % f->opnds.len))->cons = (uint8_t)wild(); break;
            case 6: if (f->opnds.len) m_func_opnd(f, (uint32_t)(rnd() % f->opnds.len))->args = wild(); break;
            case 7: if (f->opnds.len) m_func_opnd(f, (uint32_t)(rnd() % f->opnds.len))->nargs = wild(); break;
            case 8: if (f->blocks.len) m_func_block(f, (uint32_t)(rnd() % f->blocks.len))->first = wild(); break;
            case 9: if (f->blocks.len) m_func_block(f, (uint32_t)(rnd() % f->blocks.len))->params = wild(); break;
            case 10: if (f->mems.len) m_func_mem(f, (uint32_t)(rnd() % f->mems.len))->base = wild(); break;
            default: if (f->opnds.len) m_func_opnd(f, (uint32_t)(rnd() % f->opnds.len))->fixed = (uint8_t)wild(); break;
            }
        }
        m_vrule first;
        g_err e = m_verify_func(&m, f, rnd() % 2, nullptr, &first);
        CHECK(e == G_OK || e == G_ERR_VERIFY);
        reported += e == G_ERR_VERIFY;
        g_arena a;
        g_arena_init(&a, 0);
        g_memsink t;
        (void)text_of(&m, &a, &t); /* printing a broken function must not crash either */
        g_arena_free(&a);
        m_mod_free(&m);
    }
    CHECK(count == 0 || reported > count / 2);
    printf("mir_test: %ld broken functions, %ld reported\n", count, reported);
}

/* Read-only data of the module (a trap record): a copy of its bytes, a power-of-two alignment. */
static void test_data(void) {
    m_mod m;
    OK(m_mod_init(&m, &toy));
    uint8_t bytes[3] = {1, 2, 3};
    uint32_t k = M_NONE, e = M_NONE;
    OK(m_mod_data(&m, "rec", 3, bytes, 3, 4, &k));
    bytes[0] = 9;
    const m_sym *ms = g_vec_at(&m.syms, k);
    CHECK(ms->kind == M_SK_DATA && ms->local && ms->nbytes == 3 && ms->align == 4 && ms->bytes[0] == 1 && strcmp(ms->name, "rec") == 0);
    CHECK(m_mod_data(&m, "x", 1, bytes, 3, 3, &e) == G_ERR_INVALID_ARG);
    CHECK(m_mod_data(&m, "x", 1, nullptr, 3, 4, &e) == G_ERR_INVALID_ARG);
    uint32_t r = M_NONE;
    OK(m_mod_data(&m, "far", 3, "\0\0\0\0\0\0\0\0", 8, 4, &r));
    OK(m_mod_dist(&m, r, (const m_dist[]){{0, k}, {4, k}}, 2));
    ms = g_vec_at(&m.syms, r);
    CHECK(ms->ndist == 2 && ms->dist[1].at == 4 && ms->dist[1].to == k);
    static const m_dist wrong[][2] = {{{4, 0}, {0, 0}}, {{0, 0}, {0, 0}}, {{0, 0}, {8, 0}}, {{2, 0}, {4, 0}}, {{0, 1}, {4, 0}}, {{0, 0}, {4, 9}}};
    for (unsigned i = 0; i < 6; i++) CHECK(m_mod_dist(&m, r, wrong[i], 2) == G_ERR_INVALID_ARG);
    CHECK(m_mod_dist(&m, k, (const m_dist[]){{0, k}}, 1) == G_ERR_INVALID_ARG); /* three bytes hold none */
    CHECK(m_mod_dist(&m, 9, nullptr, 0) == G_ERR_INVALID_ARG && m_mod_dist(&m, r, nullptr, 1) == G_ERR_INVALID_ARG);
    OK(m_mod_data(&m, "empty", 5, nullptr, 0, 1, &e));
    CHECK(((const m_sym *)g_vec_at(&m.syms, e))->nbytes == 0);
    uint32_t f = M_NONE;
    OK(m_mod_sym(&m, "f", 1, M_SK_FUNC, &f));
    CHECK(!((const m_sym *)g_vec_at(&m.syms, f))->local);
    m_mod_free(&m);
}

int main(int argc, char **argv) {
    bool update = argc == 3 && strcmp(argv[1], "--update") == 0;
    if (!update && argc != 2) {
        fprintf(stderr, "usage: mir_test [--update] GOLDEN\n");
        return 2;
    }
    test_good(argv[argc - 1], update);
    if (!update) {
        test_rejects();
        test_data();
        const char *env = getenv("LOWEND_FUZZ_COUNT");
        test_fuzz(env ? strtol(env, nullptr, 10) : 20000);
    }
    printf("mir_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
