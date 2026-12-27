/* sim_test.c - what the simulator does beyond one instruction's arithmetic, which
 * x64_cpu_test compares with the CPU: defined bits through virtual registers (a narrow def
 * keeps the upper bits of the use it reuses, a fresh one has none), flag bits a writer leaves
 * undefined, flags changed between a flags value's writer and its reader, push and pop, the stops of control flow, refused memory, and ops it does not run.
 */
#include "m_sim.h"

#include <stdio.h>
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

static uint8_t stack[64];
#define STACK_TOP 0x1000u /* stack[] holds 0x1000 - 64 .. 0x1000 */

static bool st_load(void *ctx, uint64_t a, unsigned n, uint64_t *out) {
    (void)ctx;
    if (a < STACK_TOP - sizeof stack || a + n > STACK_TOP) return false;
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++) v |= (uint64_t)stack[a - (STACK_TOP - sizeof stack) + i] << (8 * i);
    *out = v;
    return true;
}
static bool st_store(void *ctx, uint64_t a, unsigned n, uint64_t v) {
    (void)ctx;
    if (a < STACK_TOP - sizeof stack || a + n > STACK_TOP) return false;
    for (unsigned i = 0; i < n; i++) stack[a - (STACK_TOP - sizeof stack) + i] = (uint8_t)(v >> (8 * i));
    return true;
}

/* the same stack with a defined mask by byte, for an 8-byte move carrying undefined bits */
static uint8_t stack_d[64];
static bool st_load_d(void *ctx, uint64_t a, unsigned n, uint64_t *out, uint64_t *def) {
    if (!st_load(ctx, a, n, out)) return false;
    uint64_t d = 0;
    for (unsigned i = 0; i < n; i++) d |= (uint64_t)stack_d[a - (STACK_TOP - sizeof stack) + i] << (8 * i);
    *def = n == 8 ? d : d | ~((1ull << (8 * n)) - 1);
    return true;
}
static bool st_store_d(void *ctx, uint64_t a, unsigned n, uint64_t v, uint64_t d) {
    if (!st_store(ctx, a, n, v)) return false;
    for (unsigned i = 0; i < n; i++) stack_d[a - (STACK_TOP - sizeof stack) + i] = (uint8_t)(d >> (8 * i));
    return true;
}

typedef struct {
    m_mod m;
    m_func *f;
    m_simval v[32];
    m_simstate s;
    uint32_t last;
} t;

static void setup(t *x) {
    memset(x, 0, sizeof *x);
    OK(m_mod_init(&x->m, t_x64_target()));
    uint32_t s;
    OK(m_mod_sym(&x->m, "f", 1, M_SK_FUNC, &s));
    OK(m_func_new(&x->m, s, &x->f));
    for (unsigned i = 0; i < 32; i++) {
        uint32_t v;
        OK(m_vreg_new(&x->m, x->f, i < 16 ? M_RC_INT : M_RC_FLAGS, i < 16 ? 8 : 0, &v));
    }
    x->s = (m_simstate){.m = &x->m, .f = x->f, .v = x->v, .load = st_load, .store = st_store};
    x->s.p[T_RSP] = (m_simval){STACK_TOP, ~0ull, 0, 0};
}

/* emits and runs one instruction */
static m_simstop run(t *x, unsigned op, unsigned w, unsigned cc, const m_opnd *ops, uint32_t n) {
    OK(m_emit(&x->m, x->f, x->f->entry, op, w, cc, ops, n, M_NONE, &x->last));
    return m_sim_inst(&x->s, m_func_inst(x->f, x->last));
}
#define RUN(x, op, w, cc, ...)                                                              \
    run(x, T_X64_##op, w, cc, (const m_opnd[]){__VA_ARGS__},                                \
        sizeof((const m_opnd[]){__VA_ARGS__}) / sizeof(m_opnd))
#define V(i) m_use(i, M_C_REG)
#define DV(i) m_def(i, M_C_REG)
#define F(i) (16 + (i))
#define FULL(x, i, val) ((x)->v[i] = (m_simval){val, ~0ull, 0, 0})

static void test_defined_bits(void) {
    t x;
    setup(&x);
    FULL(&x, 0, 0x1111222233334444);
    /* setcc into a fresh register: only the low byte is defined */
    x.v[F(0)] = (m_simval){T_ZF, T_ZF | T_CF, 0, 0};
    x.s.flags = T_ZF;
    x.s.fdef = T_ZF | T_CF;
    CHECK(RUN(&x, SETCC, 1, T_CC_E, DV(1), m_flags_use(F(0))) == M_SIM_NEXT);
    CHECK(x.v[1].v == 1 && x.v[1].d == 0xff);
    /* used at 64 bits without widening: caught */
    CHECK(RUN(&x, ADD, 8, 0, m_reuse(DV(2), 1), V(1), V(0)) == M_SIM_UNDEF);
    /* widened first: fine */
    CHECK(RUN(&x, MOVZB, 4, 0, DV(3), V(1)) == M_SIM_NEXT);
    CHECK(x.v[3].v == 1 && x.v[3].d == ~0ull);
    CHECK(RUN(&x, ADD, 8, 0, m_reuse(DV(4), 1), V(3), V(0)) == M_SIM_NEXT);
    CHECK(x.v[4].v == 0x1111222233334445);
    /* a 16-bit def reusing a full use keeps that use's upper bits, defined */
    CHECK(RUN(&x, ADD, 2, 0, m_reuse(DV(5), 1), V(0), m_imm(1)) == M_SIM_NEXT);
    CHECK(x.v[5].v == 0x1111222233334445 && x.v[5].d == ~0ull);
    /* a 32-bit def clears the upper half, defined */
    CHECK(RUN(&x, MOV, 4, 0, DV(6), V(0)) == M_SIM_NEXT);
    CHECK(x.v[6].v == 0x33334444 && x.v[6].d == ~0ull);
    /* an 8-bit mov into a fresh register: upper bits undefined (a widening must follow) */
    CHECK(RUN(&x, MOV, 1, 0, DV(7), V(0)) == M_SIM_NEXT);
    CHECK(x.v[7].d == 0xff);
    CHECK(RUN(&x, MOV, 2, 0, DV(8), V(7)) == M_SIM_UNDEF);
    /* bsf of zero leaves its destination undefined */
    FULL(&x, 9, 0);
    CHECK(RUN(&x, BSF, 8, 0, DV(10), V(9), m_flags_def(F(1))) == M_SIM_NEXT);
    CHECK(x.v[10].d == 0 && (x.v[F(1)].v & T_ZF) && x.v[F(1)].d == T_ZF);
    /* an 8-byte mov copies undefined bits as undefined (a spill); reading them stops */
    CHECK(RUN(&x, MOV, 8, 0, DV(11), V(10)) == M_SIM_NEXT);
    CHECK(x.v[11].d == 0);
    CHECK(RUN(&x, MOV, 4, 0, DV(6), V(11)) == M_SIM_UNDEF);
    /* an address register must be fully defined */
    m_mem mm = {7, M_NONE, 0, 0, 1, 0, 0, M_NONE, M_NONE};
    uint32_t mi;
    OK(m_mem_new(&x.m, x.f, &mm, &mi));
    CHECK(RUN(&x, MOV, 8, 0, DV(12), m_memop(mi)) == M_SIM_UNDEF);
    /* memory: without a defined mask an 8-byte store of undefined bits stops */
    FULL(&x, 13, STACK_TOP - 16);
    m_mem ms = {13, M_NONE, 0, 0, 1, 0, 0, M_NONE, M_NONE};
    uint32_t mk;
    OK(m_mem_new(&x.m, x.f, &ms, &mk));
    CHECK(RUN(&x, MOV, 8, 0, m_memop(mk), V(7)) == M_SIM_UNDEF);
    /* with one, the store keeps the mask: the defined low byte reads, wider reads stop */
    memset(stack_d, 0xff, sizeof stack_d);
    x.s.load_d = st_load_d;
    x.s.store_d = st_store_d;
    CHECK(RUN(&x, MOV, 8, 0, m_memop(mk), V(7)) == M_SIM_NEXT);
    CHECK(stack_d[64 - 16] == 0xff && stack_d[64 - 15] == 0);
    CHECK(RUN(&x, MOV, 1, 0, DV(14), m_memop(mk)) == M_SIM_NEXT);
    CHECK((x.v[14].d & 0xff) == 0xff && (x.v[14].v & 0xff) == (x.v[7].v & 0xff));
    CHECK(RUN(&x, MOV, 2, 0, DV(14), m_memop(mk)) == M_SIM_UNDEF);
    CHECK(RUN(&x, ADD, 8, 0, m_reuse(DV(15), 1), V(13), m_memop(mk)) == M_SIM_UNDEF);
    /* and an 8-byte load carries it back to a register */
    CHECK(RUN(&x, MOV, 8, 0, DV(14), m_memop(mk)) == M_SIM_NEXT);
    CHECK(x.v[14].d == 0xff);
    /* push and pop carry them too (a frame saving a register whose upper bits are open) */
    CHECK(RUN(&x, PUSH, 8, 0, V(7)) == M_SIM_NEXT);
    CHECK(x.s.p[T_RSP].v == STACK_TOP - 8 && stack_d[64 - 8] == 0xff && stack_d[64 - 7] == 0);
    CHECK(RUN(&x, POP, 8, 0, DV(15)) == M_SIM_NEXT);
    CHECK(x.s.p[T_RSP].v == STACK_TOP && x.v[15].d == 0xff && (x.v[15].v & 0xff) == (x.v[7].v & 0xff));
    m_mod_free(&x.m);
}

static void test_flags(void) {
    t x;
    setup(&x);
    FULL(&x, 0, 3);
    FULL(&x, 1, 5);
    /* imul defines CF and OF only: a branch on ZF after it reads undefined bits */
    CHECK(RUN(&x, IMUL, 8, 0, m_reuse(DV(2), 1), V(0), V(1), m_flags_def(F(0))) == M_SIM_NEXT);
    CHECK(x.v[F(0)].d == (T_CF | T_OF) && x.v[2].v == 15);
    CHECK(RUN(&x, JCC, 0, T_CC_E, m_blockop(0, M_NONE, 0), m_flags_use(F(0))) == M_SIM_UNDEF);
    CHECK(RUN(&x, JCC, 0, T_CC_O, m_blockop(0, M_NONE, 0), m_flags_use(F(0))) == M_SIM_NEXT);
    /* a shift clobbers them all */
    FULL(&x, 3, 2);
    CHECK(RUN(&x, CMP, 8, 0, V(0), V(1), m_flags_def(F(1))) == M_SIM_NEXT);
    CHECK(x.v[F(1)].d == (T_CF | T_PF | T_AF | T_ZF | T_SF | T_OF) && (x.v[F(1)].v & T_CF));
    CHECK(RUN(&x, SHL, 8, 0, m_reuse(DV(4), 1), V(0), m_imm(1)) == M_SIM_NEXT);
    CHECK(x.s.fdef == 0);
    /* the flags value still holds what cmp wrote, but the one flags register does not */
    CHECK(RUN(&x, SETCC, 1, T_CC_B, DV(5), m_flags_use(F(1))) == M_SIM_UNDEF);
    /* nor when a later writer changed a bit the reader needs */
    CHECK(RUN(&x, CMP, 8, 0, V(0), V(1), m_flags_def(F(4))) == M_SIM_NEXT);
    CHECK(RUN(&x, CMP, 8, 0, V(1), V(0), m_flags_def(F(5))) == M_SIM_NEXT);
    CHECK(RUN(&x, SETCC, 1, T_CC_B, DV(9), m_flags_use(F(4))) == M_SIM_UNDEF);
    CHECK(RUN(&x, SETCC, 1, T_CC_B, DV(9), m_flags_use(F(5))) == M_SIM_NEXT && x.v[9].v == 0);
    /* a mov between keeps them */
    CHECK(RUN(&x, MOV, 8, 0, DV(10), V(0)) == M_SIM_NEXT);
    CHECK(RUN(&x, SETCC, 1, T_CC_A, DV(11), m_flags_use(F(5))) == M_SIM_NEXT && x.v[11].v == 1);
    /* adc reads CF from its flags value */
    x.v[F(2)] = (m_simval){T_CF, T_CF, 0, 0};
    x.s.flags = T_CF;
    x.s.fdef = T_CF;
    CHECK(RUN(&x, ADC, 8, 0, m_reuse(DV(6), 1), V(0), V(1), m_flags_use(F(2)), m_flags_def(F(3))) == M_SIM_NEXT);
    CHECK(x.v[6].v == 9);
    x.v[F(2)] = (m_simval){0, T_ZF, 0, 0};
    CHECK(RUN(&x, ADC, 8, 0, m_reuse(DV(7), 1), V(0), V(1), m_flags_use(F(2))) == M_SIM_UNDEF);
    /* a reader with no flags value is not run */
    CHECK(RUN(&x, SETCC, 1, T_CC_B, DV(8)) == M_SIM_UNSUPPORTED);
    m_mod_free(&x.m);
}

static void test_stack_and_control(void) {
    t x;
    setup(&x);
    x.s.p[T_RBX] = (m_simval){0xabcdef, ~0ull, 0, 0};
    CHECK(RUN(&x, PUSH, 8, 0, m_preg(T_RBX, M_USE)) == M_SIM_NEXT);
    CHECK(x.s.p[T_RSP].v == STACK_TOP - 8);
    CHECK(RUN(&x, PUSH, 8, 0, m_imm(-2)) == M_SIM_NEXT);
    CHECK(RUN(&x, POP, 8, 0, m_preg(T_RCX, M_DEF)) == M_SIM_NEXT);
    CHECK(x.s.p[T_RCX].v == (uint64_t)-2);
    CHECK(RUN(&x, POP, 8, 0, m_preg(T_RDX, M_DEF)) == M_SIM_NEXT);
    CHECK(x.s.p[T_RDX].v == 0xabcdef && x.s.p[T_RSP].v == STACK_TOP);
    CHECK(RUN(&x, POP, 8, 0, m_preg(T_RDX, M_DEF)) == M_SIM_MEMORY); /* above the stack */
    x.v[F(0)] = (m_simval){T_ZF, T_ZF, 0, 0};
    x.s.flags = T_ZF;
    x.s.fdef = T_ZF;
    CHECK(RUN(&x, JCC, 0, T_CC_E, m_blockop(3, M_NONE, 0), m_flags_use(F(0))) == M_SIM_BRANCH && x.s.block == 3);
    CHECK(RUN(&x, JCC, 0, T_CC_NE, m_blockop(3, M_NONE, 0), m_flags_use(F(0))) == M_SIM_NEXT);
    CHECK(RUN(&x, JMP, 0, 0, m_blockop(5, M_NONE, 0)) == M_SIM_BRANCH && x.s.block == 5);
    CHECK(RUN(&x, CALL, 0, 0, m_symop(0)) == M_SIM_CALL && x.s.target == 0);
    x.s.p[T_RAX] = (m_simval){0x4000, ~0ull, 0, 0};
    CHECK(RUN(&x, CALLR, 0, 0, m_preg(T_RAX, M_USE)) == M_SIM_CALL && x.s.target == M_NONE && x.s.addr == 0x4000);
    OK(m_emit(&x.m, x.f, x.f->entry, T_X64_RET, 0, 0, nullptr, 0, M_NONE, &x.last));
    CHECK(m_sim_inst(&x.s, m_func_inst(x.f, x.last)) == M_SIM_RET);
    OK(m_emit(&x.m, x.f, x.f->entry, T_X64_UD2, 0, 0, nullptr, 0, M_NONE, &x.last));
    CHECK(m_sim_inst(&x.s, m_func_inst(x.f, x.last)) == M_SIM_INVALID_OP);
    /* division by zero, and an M-IR op the simulator leaves to its caller */
    x.s.p[T_RCX] = (m_simval){0, ~0ull, 0, 0};
    CHECK(RUN(&x, DIV, 8, 0, m_preg(T_RAX, M_DEF), m_preg(T_RDX, M_DEF), m_preg(T_RAX, M_USE), m_preg(T_RDX, M_USE),
              m_preg(T_RCX, M_USE)) == M_SIM_DIVIDE);
    OK(m_emit(&x.m, x.f, x.f->entry, M_OP_ARGS, 0, 0, nullptr, 0, M_NONE, &x.last));
    CHECK(m_sim_inst(&x.s, m_func_inst(x.f, x.last)) == M_SIM_UNSUPPORTED);
    m_mod_free(&x.m);
}

static void test_cc_table(void) {
    /* each condition code reads exactly the bits the table says: flipping any other bit
     * never changes its answer */
    const m_target *tg = t_x64_target();
    for (unsigned cc = 0; cc < T_NCC; cc++)
        for (unsigned f = 0; f < 64; f++)
            for (unsigned b = 0; b < 6; b++) {
                uint64_t bit = 1ull << b;
                if (tg->ccreads[cc] & bit) continue;
                CHECK(m_sim_cc(cc, f) == m_sim_cc(cc, f ^ bit));
            }
    /* and the pairs are opposites */
    for (unsigned cc = 0; cc < T_NCC; cc += 2)
        for (unsigned f = 0; f < 64; f++) CHECK(m_sim_cc(cc, f) != m_sim_cc(cc + 1, f));
}


/* ---- whole functions ------------------------------------------------------------------------ */

typedef struct {
    m_mod m;
    m_func *f;
    uint32_t b;
    m_simval v[64];
    m_simstate s;
    uint32_t ext, trap;
} fn;

static uint32_t vreg(fn *x, m_rclass c) {
    uint32_t v = M_NONE;
    OK(m_vreg_new(&x->m, x->f, c, c == M_RC_FLAGS ? 0 : 8, &v));
    return v;
}
static uint32_t block(fn *x) {
    uint32_t b = M_NONE;
    OK(m_block_new(&x->m, x->f, &b));
    return b;
}
static void param(fn *x, uint32_t b, uint32_t v) { OK(m_block_param(&x->m, x->f, b, v)); }
static void emit(fn *x, unsigned op, unsigned w, unsigned cc, const m_opnd *ops, uint32_t n) {
    OK(m_emit(&x->m, x->f, x->b, op, w, cc, ops, n, M_NONE, nullptr));
}
#define E(x, op, w, cc, ...)                                                                \
    emit(x, op, w, cc, (const m_opnd[]){__VA_ARGS__}, sizeof((const m_opnd[]){__VA_ARGS__}) / sizeof(m_opnd))
static m_opnd jump_to(fn *x, uint32_t b, const uint32_t *vals, uint32_t n) {
    uint32_t first = M_NONE;
    if (n) OK(m_values(&x->m, x->f, vals, n, &first));
    return m_blockop(b, n ? first : M_NONE, n);
}
#define FX(o, r) m_fixed(o, r)

static m_simstop handler(void *ctx, m_simstate *s, const m_simval *regs, uint32_t sym, uint64_t addr) {
    fn *x = ctx;
    (void)addr;
    if (sym == x->trap) {
        s->addr = regs[T_RDI].v;
        return M_SIM_TRAP;
    }
    if (sym != x->ext || regs[T_RDI].d != ~0ull) return M_SIM_UNDEF;
    s->p[T_RAX] = (m_simval){regs[T_RDI].v * 2, ~0ull, 0, 0}; /* ext(x) = 2x */
    return M_SIM_NEXT;
}

static void fn_start(fn *x, const char *name) {
    memset(x, 0, sizeof *x);
    OK(m_mod_init(&x->m, t_x64_target()));
    uint32_t s;
    OK(m_mod_sym(&x->m, name, strlen(name), M_SK_FUNC, &s));
    OK(m_mod_sym(&x->m, "ext", 3, M_SK_EXTERN, &x->ext));
    OK(m_mod_sym(&x->m, "__lw_trap", 7, M_SK_EXTERN, &x->trap));
    OK(m_func_new(&x->m, s, &x->f));
    x->b = x->f->entry;
}

/* verifies the function (virtual or allocated), then runs it with rdi, rsi */
static m_simstop fn_run(fn *x, bool alloc, uint64_t a0, uint64_t a1, uint64_t limit) {
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink diag;
    g_memsink_init(&diag, &a);
    m_vrule first;
    g_err e = m_verify_func(&x->m, x->f, alloc, &diag.sink, &first);
    CHECK(e == G_OK);
    if (e != G_OK) fprintf(stderr, "%.*s", (int)diag.len, diag.data);
    g_arena_free(&a);
    CHECK(x->f->vregs.len <= 64);
    x->s = (m_simstate){.m = &x->m, .f = x->f, .v = x->v, .call = handler, .ctx = x};
    x->s.p[T_RDI] = (m_simval){a0, ~0ull, 0, 0};
    x->s.p[T_RSI] = (m_simval){a1, ~0ull, 0, 0};
    x->s.p[T_RSP] = (m_simval){0x1000, ~0ull, 0, 0};
    return m_sim_run(&x->s, limit);
}

/* sum(n) = n + (n - 1) + ... + 1, by a loop whose header takes (i, acc) */
static void build_sum(fn *x) {
    fn_start(x, "sum");
    uint32_t n = vreg(x, M_RC_INT), z = vreg(x, M_RC_INT), i = vreg(x, M_RC_INT), acc = vreg(x, M_RC_INT);
    uint32_t fl = vreg(x, M_RC_FLAGS), acc2 = vreg(x, M_RC_INT), i2 = vreg(x, M_RC_INT);
    uint32_t head = block(x), body = block(x), done = block(x);
    param(x, head, i);
    param(x, head, acc);
    E(x, M_OP_ARGS, 0, 0, FX(m_def(n, M_C_ANY), T_RDI));
    E(x, T_X64_MOV, 8, 0, m_def(z, M_C_REG), m_imm(0));
    E(x, T_X64_JMP, 0, 0, jump_to(x, head, (uint32_t[]){n, z}, 2));
    x->b = head;
    E(x, T_X64_CMP, 8, 0, m_use(i, M_C_REG), m_imm(0), m_flags_def(fl));
    E(x, T_X64_JCC, 0, T_CC_E, m_blockop(done, M_NONE, 0), m_flags_use(fl));
    E(x, T_X64_JMP, 0, 0, m_blockop(body, M_NONE, 0));
    x->b = body;
    E(x, T_X64_ADD, 8, 0, m_reuse(m_def(acc2, M_C_REG), 1), m_use(acc, M_C_REG), m_use(i, M_C_REG));
    E(x, T_X64_SUB, 8, 0, m_reuse(m_def(i2, M_C_REG), 1), m_use(i, M_C_REG), m_imm(1));
    E(x, T_X64_JMP, 0, 0, jump_to(x, head, (uint32_t[]){i2, acc2}, 2));
    x->b = done;
    E(x, T_X64_RET, 0, 0, FX(m_use(acc, M_C_REG), T_RAX));
}

static void test_run_loop(void) {
    fn x;
    build_sum(&x);
    CHECK(fn_run(&x, false, 10, 0, 10000) == M_SIM_RET);
    CHECK(x.s.p[T_RAX].v == 55 && x.s.p[T_RAX].d == ~0ull);
    CHECK(fn_run(&x, false, 0, 0, 10000) == M_SIM_RET && x.s.p[T_RAX].v == 0);
    CHECK(fn_run(&x, false, 1000000, 0, 100) == M_SIM_LIMIT && x.s.steps == 101);
    m_mod_free(&x.m);
}

/* swap three times: the header takes (x, y, k) and passes (y, x, k - 1); a copy one value
 * at a time would leave x == y */
static void test_run_parallel_copy(void) {
    fn x;
    fn_start(&x, "swap");
    uint32_t a = vreg(&x, M_RC_INT), b = vreg(&x, M_RC_INT), c = vreg(&x, M_RC_INT);
    uint32_t p = vreg(&x, M_RC_INT), q = vreg(&x, M_RC_INT), k = vreg(&x, M_RC_INT), fl = vreg(&x, M_RC_FLAGS);
    uint32_t k2 = vreg(&x, M_RC_INT), r = vreg(&x, M_RC_INT);
    uint32_t head = block(&x), body = block(&x), done = block(&x);
    param(&x, head, p);
    param(&x, head, q);
    param(&x, head, k);
    E(&x, M_OP_ARGS, 0, 0, FX(m_def(a, M_C_ANY), T_RDI), FX(m_def(b, M_C_ANY), T_RSI));
    E(&x, T_X64_MOV, 8, 0, m_def(c, M_C_REG), m_imm(3));
    E(&x, T_X64_JMP, 0, 0, jump_to(&x, head, (uint32_t[]){a, b, c}, 3));
    x.b = head;
    E(&x, T_X64_CMP, 8, 0, m_use(k, M_C_REG), m_imm(0), m_flags_def(fl));
    E(&x, T_X64_JCC, 0, T_CC_E, m_blockop(done, M_NONE, 0), m_flags_use(fl));
    E(&x, T_X64_JMP, 0, 0, m_blockop(body, M_NONE, 0));
    x.b = body;
    E(&x, T_X64_SUB, 8, 0, m_reuse(m_def(k2, M_C_REG), 1), m_use(k, M_C_REG), m_imm(1));
    E(&x, T_X64_JMP, 0, 0, jump_to(&x, head, (uint32_t[]){q, p, k2}, 3));
    x.b = done;
    E(&x, T_X64_SUB, 8, 0, m_reuse(m_def(r, M_C_REG), 1), m_use(p, M_C_REG), m_use(q, M_C_REG));
    E(&x, T_X64_RET, 0, 0, FX(m_use(r, M_C_REG), T_RAX));
    CHECK(fn_run(&x, false, 10, 3, 1000) == M_SIM_RET);
    CHECK(x.s.p[T_RAX].v == (uint64_t)-7); /* after three swaps x = 3, y = 10 */
    m_mod_free(&x.m);
}

/* ext(n) + n: before allocation n lives in a virtual register across the call; after it, a
 * version that keeps n in rdi (which the call clobbers) is caught */
static void test_run_call(void) {
    fn x;
    fn_start(&x, "call");
    uint32_t n = vreg(&x, M_RC_INT), e = vreg(&x, M_RC_INT), r = vreg(&x, M_RC_INT);
    E(&x, M_OP_ARGS, 0, 0, FX(m_def(n, M_C_ANY), T_RDI));
    E(&x, T_X64_CALL, 0, 0, m_symop(x.ext), FX(m_use(n, M_C_REG), T_RDI), FX(m_def(e, M_C_REG), T_RAX));
    E(&x, T_X64_ADD, 8, 0, m_reuse(m_def(r, M_C_REG), 1), m_use(e, M_C_REG), m_use(n, M_C_REG));
    E(&x, T_X64_RET, 0, 0, FX(m_use(r, M_C_REG), T_RAX));
    CHECK(fn_run(&x, false, 21, 0, 100) == M_SIM_RET && x.s.p[T_RAX].v == 63);
    m_mod_free(&x.m);

    /* allocated, wrongly: n stays in rdi */
    fn_start(&x, "call_alloc");
    E(&x, T_X64_CALL, 0, 0, m_symop(x.ext), m_preg(T_RDI, M_USE), m_preg(T_RAX, M_DEF));
    E(&x, T_X64_ADD, 8, 0, m_preg(T_RAX, M_DEF), m_preg(T_RAX, M_USE), m_preg(T_RDI, M_USE));
    E(&x, T_X64_RET, 0, 0, m_preg(T_RAX, M_USE));
    CHECK(fn_run(&x, true, 21, 0, 100) == M_SIM_UNDEF);
    CHECK(x.s.at_inst == 1);
    m_mod_free(&x.m);

    /* allocated, rightly: n saved in rbx, which the call keeps */
    fn_start(&x, "call_alloc_ok");
    E(&x, T_X64_MOV, 8, 0, m_preg(T_RBX, M_DEF), m_preg(T_RDI, M_USE));
    E(&x, T_X64_CALL, 0, 0, m_symop(x.ext), m_preg(T_RDI, M_USE), m_preg(T_RAX, M_DEF));
    E(&x, T_X64_ADD, 8, 0, m_preg(T_RAX, M_DEF), m_preg(T_RAX, M_USE), m_preg(T_RBX, M_USE));
    E(&x, T_X64_RET, 0, 0, m_preg(T_RAX, M_USE));
    CHECK(fn_run(&x, true, 21, 0, 100) == M_SIM_RET && x.s.p[T_RAX].v == 63);
    m_mod_free(&x.m);

    /* a trap ends the run with its code */
    fn_start(&x, "trap");
    E(&x, T_X64_MOV, 4, 0, m_preg(T_RDI, M_DEF), m_imm(7));
    E(&x, T_X64_CALL, 0, 0, m_symop(x.trap), m_preg(T_RDI, M_USE));
    OK(m_emit(&x.m, x.f, x.b, T_X64_UD2, 0, 0, nullptr, 0, M_NONE, nullptr));
    CHECK(fn_run(&x, true, 0, 0, 100) == M_SIM_TRAP && x.s.addr == 7);
    m_mod_free(&x.m);
}

int main(void) {
    test_defined_bits();
    test_flags();
    test_stack_and_control();
    test_cc_table();
    test_run_loop();
    test_run_parallel_copy();
    test_run_call();
    printf("sim_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
