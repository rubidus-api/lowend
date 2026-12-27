/* x64_cpu_test.c - the simulator's meaning of each x86-64 row against the CPU.
 *
 * One source, built twice:
 *   x64_cpu_gen --emit OUT.s   writes, for every case, a stub that runs one instruction of
 *                              the table (its AT&T text from t_x64_inst_text), plus the code
 *                              that loads the registers and flags before it and saves them
 *                              after it;
 *   x64_cpu_run                (this file with -DLW_CPU_RUN, linked with OUT.s) makes the same
 *                              cases in the same order, runs each stub on the CPU and the
 *                              instruction in the simulator from the same registers, flags
 *                              and memory, and compares every register, the flags the row
 *                              defines (all of them for a row that leaves the flags alone) and
 *                              the memory. Division faults are compared too: the simulator's
 *                              #DE against the CPU's SIGFPE.
 *
 * The xmm registers are loaded and compared whole, each half with its defined bits. Packed
 * rows: lanes of a byte take every pair of values, wider ones every pair of values at the
 * edges, each pair in one lane or another, and every immediate that means something apart.
 *
 * Floats: they are loaded and compared like the general registers; f32 values in a register carry other bits above them, so a scalar write that
 * must keep them is checked. Float operands take ±0, ±1, ±inf, quiet and signalling NaNs with
 * and without payload and of either sign, the smallest and largest subnormals and normals,
 * and the values at the edges of each integer conversion; two-operand rows take every pair.
 *
 * Cases: every row but control flow, push and pop (the atomic rows too: xchg and lock xadd
 * with memory, lock cmpxchg equal and not equal at its width, mfence); every width; each operand in a register,
 * an immediate where the row takes one and memory where it takes it (unaligned too); values at
 * the edges (0, 1, -1, MIN, MAX, bits above the width set); shift counts 0, 1, width - 1,
 * width, width + 1, 31 - 33, 63, 64, 255; all 32 combinations of CF PF ZF SF OF for each
 * condition code.
 */
#define _POSIX_C_SOURCE 200809L /* sigaction, sigsetjmp */
#include "m_sim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static long checks;
#define CHECK(c)                                                                            \
    do {                                                                                    \
        checks++;                                                                           \
        if (!(c)) {                                                                         \
            failures++;                                                                     \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
        }                                                                                   \
    } while (0)
#define OK(e) CHECK((e) == G_OK)

#define MEMSIZE 256
#define MEMBASE 128 /* r9 points here */

/* the registers an operand may take; rax rcx rdx are left to the rows that fix them, r9 is
 * the memory base, r11 the index, rsp the stack */
static const unsigned pool[] = {T_RBX, T_RSI, T_RDI, T_R8, T_R10, T_R12, T_R13, T_RBP, T_R14, T_R15};
#define NPOOL (sizeof pool / sizeof pool[0])

static const uint64_t vals[] = {
    0, 1, 2, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff,
    0x7fffffffffffffff, 0x8000000000000000, ~0ull, 0x123456789abcdef0, 0xfedcba9876543210, 0x5a5a5a5adeadbeef,
};
#define NVALS (sizeof vals / sizeof vals[0])
static const uint64_t few[] = {0, 1, 0x7f, 0x80, 0xffff, 0x80000000, 0x7fffffffffffffff, ~0ull, 0xfedcba9876543210};
#define NFEW (sizeof few / sizeof few[0])
static const int64_t imms[] = {0, 1, -1, 127, -128, 255, 0x1234, -32768, 65535, 0x7fffffff, -0x7fffffff - 1};
#define NIMMS (sizeof imms / sizeof imms[0])
static const uint64_t counts[] = {0, 1, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 255};
#define NCOUNTS (sizeof counts / sizeof counts[0])
static const uint64_t flagsets[] = {0, T_CF | T_PF | T_AF | T_ZF | T_SF | T_OF, T_CF, T_ZF | T_SF | T_PF};
static const unsigned xpool[] = {T_XMM0 + 1, T_XMM0 + 2, T_XMM0 + 7, T_XMM0 + 8, T_XMM0 + 15, T_XMM0, T_XMM0 + 11};
#define NXPOOL (sizeof xpool / sizeof xpool[0])
static const uint64_t f64s[] = {
    0, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000, 0x3ff8000000000000, 0x3fe0000000000000,
    0xbfe8000000000000, 0x4008000000000000, 0x3fd5555555555555, 0x1, 0x000fffffffffffff, 0x0010000000000000,
    0x7fefffffffffffff, 0xffefffffffffffff, 0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000000,
    0x7ff8000000000123, 0xfff8000000000456, 0x7ff0000000000001, 0xfff4000000000789, 0x43e0000000000000,
    0xc3e0000000000000, 0x43dfffffffffffff, 0x41e0000000000000, 0xc1e0000000200000, 0xc1e0000000100000,
    0x41dfffffffe00000, 0x7e37e43c8800759c, 0x4340000000000001,
};
static const uint64_t f32s[] = {
    0, 0x80000000, 0x3f800000, 0xbf800000, 0x3fc00000, 0x3f000000, 0xbf400000, 0x40400000, 0x3eaaaaab, 0x1,
    0x007fffff, 0x00800000, 0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000, 0x7fc00000, 0x7fc00123, 0xffc00456,
    0x7f800001, 0xffa00789, 0x5f000000, 0xdf000000, 0x5effffff, 0x4f000000, 0xcf000000, 0xcf000001, 0x4effffff,
    0x7149f2ca, 0x4b800000,
};
#define NF64 (sizeof f64s / sizeof f64s[0])
#define NF32 (sizeof f32s / sizeof f32s[0])
static const uint64_t ivals_extra[] = {0x1000001, 0x20000000000001, 0x7ffffffffffffdff, 0x8000000000000400, 0xffffffff80000001};
#define NIEXTRA (sizeof ivals_extra / sizeof ivals_extra[0])

/* ---- one case -------------------------------------------------------------------------------- */

typedef struct {
    uint64_t regs[32]; /* general registers, then the low 64 bits of xmm0 - xmm15 */
    uint64_t hi[16];   /* the high 64 bits of xmm0 - xmm15 */
    uint64_t flags; /* T_* bits */
    unsigned memoff, memw; /* a memory use's value goes here */
    uint64_t memval;
} input;

typedef struct {
    m_mod m;
    m_func *f;
    uint32_t fin, fout; /* flags values */
    long ncases, nfaults;
    FILE *emit;
    g_arena a;
} gen;

static bool imm_fits(int64_t v, unsigned w) {
    if (w == 1) return v >= -128 && v <= 255;
    if (w == 2) return v >= -32768 && v <= 65535;
    return v >= INT32_MIN && v <= INT32_MAX;
}

static uint64_t filler(long n, unsigned r) { return 0x9e3779b97f4a7c15ull * (uint64_t)(n * 16 + r + 1); }

#ifdef LW_CPU_RUN
#include <setjmp.h>
#include <signal.h>

extern uint64_t lw_cpu_in[50], lw_cpu_out[50]; /* 16 registers, the flags, a gap, 16 xmm of two words each */
extern uint8_t lw_cpu_mem[MEMSIZE];
extern void (*const lw_cpu_cases[])(void);
extern const uint64_t lw_cpu_ncases;
void lw_cpu_go(void (*stub)(void));

static uint8_t simmem[MEMSIZE];
static sigjmp_buf jb;
static void on_fpe(int sig) {
    (void)sig;
    siglongjmp(jb, 1);
}

static bool in_mem(uint64_t addr, unsigned n, unsigned *off) {
    uint64_t base = (uint64_t)(uintptr_t)lw_cpu_mem;
    if (addr < base || addr - base > MEMSIZE - n) return false;
    *off = (unsigned)(addr - base);
    return true;
}
static bool sim_load(void *ctx, uint64_t addr, unsigned n, uint64_t *out) {
    (void)ctx;
    unsigned off;
    if (!in_mem(addr, n, &off)) return false;
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++) v |= (uint64_t)simmem[off + i] << (8 * i);
    *out = v;
    return true;
}
static bool sim_store(void *ctx, uint64_t addr, unsigned n, uint64_t v) {
    (void)ctx;
    unsigned off;
    if (!in_mem(addr, n, &off)) return false;
    for (unsigned i = 0; i < n; i++) simmem[off + i] = (uint8_t)(v >> (8 * i));
    return true;
}

static void run_case(gen *g, const m_inst *in, input *x, const char *what) {
    long i = g->ncases;
    x->regs[T_R9] = (uint64_t)(uintptr_t)lw_cpu_mem + MEMBASE;
    x->regs[T_R11] = 2;
    x->regs[T_RSP] = 0;
    for (unsigned k = 0; k < MEMSIZE; k++) lw_cpu_mem[k] = (uint8_t)(filler(i, k % 16) >> (8 * (k / 16 % 8)));
    for (unsigned k = 0; k < x->memw; k++) lw_cpu_mem[x->memoff + k] = (uint8_t)(x->memval >> (8 * k));
    memcpy(simmem, lw_cpu_mem, MEMSIZE);
    /* the simulator */
    m_simval vr[2];
    m_simstate s = {.m = &g->m, .f = g->f, .v = vr, .load = sim_load, .store = sim_store};
    for (unsigned r = 0; r < 32; r++) s.p[r] = (m_simval){x->regs[r], ~0ull, r < 16 ? 0 : x->hi[r - 16], ~0ull};
    s.flags = x->flags;
    s.fdef = T_CF | T_PF | T_AF | T_ZF | T_SF | T_OF;
    vr[g->fin] = (m_simval){x->flags, s.fdef, 0, 0};
    vr[g->fout] = (m_simval){0, 0, 0, 0};
    m_simstop st = m_sim_inst(&s, in);
    /* the CPU */
    for (unsigned r = 0; r < 16; r++) lw_cpu_in[r] = x->regs[r];
    for (unsigned r = 0; r < 16; r++) lw_cpu_in[18 + 2 * r] = x->regs[16 + r], lw_cpu_in[19 + 2 * r] = x->hi[r];
    lw_cpu_in[16] = m_sim_rflags(x->flags) | 2;
    memset(lw_cpu_out, 0, 50 * sizeof lw_cpu_out[0]);
    volatile bool faulted = false;
    if (sigsetjmp(jb, 1)) faulted = true;
    else lw_cpu_go(lw_cpu_cases[i]);
    g->ncases++;
    bool ok = st == M_SIM_NEXT || st == M_SIM_DIVIDE;
    CHECK(ok);
    if (!ok) {
        fprintf(stderr, "x64_cpu: case %ld (%s): the simulator stopped: %s\n", i, what, s.why ? s.why : "?");
        return;
    }
    CHECK((st == M_SIM_DIVIDE) == faulted);
    if ((st == M_SIM_DIVIDE) != faulted) {
        fprintf(stderr, "x64_cpu: case %ld (%s): simulator %s, CPU %s\n", i, what,
                st == M_SIM_DIVIDE ? "faults" : "goes on", faulted ? "faults" : "goes on");
        return;
    }
    if (faulted) {
        g->nfaults++;
        return;
    }
    bool same = true;
    for (unsigned r = 0; r < 32; r++) {
        if (r == T_RSP) continue;
        uint64_t cpu = lw_cpu_out[r < 16 ? r : 18 + 2 * (r - 16)];
        if ((cpu ^ s.p[r].v) & s.p[r].d) {
            same = false;
            fprintf(stderr, "x64_cpu: case %ld (%s): %s is %#llx on the CPU, %#llx in the simulator (defined %#llx)\n", i,
                    what, t_x64_target()->pregs[r].name, (unsigned long long)cpu, (unsigned long long)s.p[r].v,
                    (unsigned long long)s.p[r].d);
        }
        if (r >= 16 && ((lw_cpu_out[19 + 2 * (r - 16)] ^ s.p[r].vh) & s.p[r].dh)) {
            same = false;
            fprintf(stderr, "x64_cpu: case %ld (%s): the high half of %s is %#llx on the CPU, %#llx in the simulator (defined %#llx)\n",
                    i, what, t_x64_target()->pregs[r].name, (unsigned long long)lw_cpu_out[19 + 2 * (r - 16)],
                    (unsigned long long)s.p[r].vh, (unsigned long long)s.p[r].dh);
        }
    }
    uint64_t cf = m_sim_tflags(lw_cpu_out[16]);
    if ((cf ^ s.flags) & s.fdef) {
        same = false;
        fprintf(stderr, "x64_cpu: case %ld (%s): flags %#llx on the CPU, %#llx in the simulator (defined %#llx)\n", i, what,
                (unsigned long long)cf, (unsigned long long)s.flags, (unsigned long long)s.fdef);
    }
    if (memcmp(simmem, lw_cpu_mem, MEMSIZE) != 0) {
        same = false;
        fprintf(stderr, "x64_cpu: case %ld (%s): memory differs\n", i, what);
    }
    CHECK(same);
}
#else
static void run_case(gen *g, const m_inst *in, input *x, const char *what) {
    (void)x;
    (void)what;
    g_memsink t;
    g_memsink_init(&t, &g->a);
    OK(t_x64_inst_text(&g->m, g->f, 0, in, &t.sink));
    fprintf(g->emit, "lw_case_%ld:\n\t%.*s\n\tjmp lw_cpu_back\n", g->ncases, (int)t.len, t.data);
    g->ncases++;
}
#endif

/* ---- the cases --------------------------------------------------------------------------------- */

typedef struct {
    uint8_t kind[8]; /* M_OK_REG, M_OK_IMM or M_OK_MEM for each position */
    bool same;       /* both uses in one register */
} form;

static m_opnd memop(gen *g, unsigned n, unsigned *off) {
    static const struct { int32_t disp; bool index; } mf[] = {{0, false}, {-16, false}, {8, true}, {3, false}};
    unsigned j = n % 4;
    m_mem x = {T_R9, mf[j].index ? T_R11 : M_NONE, 1, 1, mf[j].index ? 4 : 1, 0, mf[j].disp, M_NONE, M_NONE};
    *off = (unsigned)(MEMBASE + mf[j].disp + (mf[j].index ? 8 : 0));
    uint32_t mi = M_NONE;
    OK(m_mem_new(&g->m, g->f, &x, &mi));
    return m_memop(mi);
}

/* The width of a row's float operands: its own, or for a conversion its float's. */
static unsigned fwidth(unsigned op, unsigned w) {
    if (op == T_X64_CVTTSS2SI || op == T_X64_CVTSS2SD || op == T_X64_CVTSI2SS) return 4;
    if (op == T_X64_CVTTSD2SI || op == T_X64_CVTSD2SS || op == T_X64_CVTSI2SD) return 8;
    return w;
}

static uint64_t high[8]; /* the high halves one() gives xmm operands of a packed row, by position */
static bool is_packed_row(unsigned op) { return op >= T_X64_PADDB && op <= T_X64_CMPPD; }

/* Builds and runs one case: values for the use positions in order (vals_at[k]). */
static void one(gen *g, unsigned op, unsigned w, unsigned cc, const form *fm, const uint64_t *vk, uint64_t flags) {
    const m_instdesc *d = m_desc(t_x64_target(), op);
    input x = {.flags = flags, .memw = 0};
    for (unsigned r = 0; r < 32; r++) x.regs[r] = filler(g->ncases, r);
    for (unsigned r = 0; r < 16; r++) x.hi[r] = filler(g->ncases, 32 + r);
    m_opnd ops[8];
    unsigned regs[8] = {0};
    for (unsigned pass = 0; pass < 2; pass++)
        for (unsigned k = 0; k < d->nops; k++) {
            const m_opdesc *p = &d->ops[k];
            if ((p->role == M_DEF) != (pass == 1)) continue;
            if (fm->kind[k] == M_OK_MEM) {
                ops[k] = memop(g, (unsigned)g->ncases, &x.memoff);
                if (p->role == M_USE) {
                    x.memw = op == T_X64_MOVZB || op == T_X64_MOVSB ? 1 : op == T_X64_MOVZW || op == T_X64_MOVSW ? 2 : op == T_X64_MOVSL ? 4 : w;
                    if (p->cls == M_RC_FLOAT) x.memw = w == 16 ? 0 : fwidth(op, w); /* 16 bytes: what is there */
                    x.memval = vk[k];
                }
                continue;
            }
            if (fm->kind[k] == M_OK_IMM) {
                ops[k] = m_imm((int64_t)vk[k]);
                continue;
            }
            if (p->reuse != M_P_NONE) {
                regs[k] = regs[p->reuse];
                ops[k] = m_reuse(m_preg(regs[k], M_DEF), p->reuse);
                ops[k].cons = M_C_REUSE;
                continue;
            }
            unsigned r = p->fixed != M_P_NONE    ? p->fixed
                         : p->cls == M_RC_FLOAT ? xpool[(g->ncases + 3 * k) % NXPOOL]
                                                : pool[(g->ncases + 3 * k) % NPOOL];
            if (fm->same && p->role == M_USE && k > 0 && d->ops[k - 1].role == M_USE && d->ops[k - 1].fixed == M_P_NONE &&
                p->fixed == M_P_NONE)
                r = regs[k - 1];
            regs[k] = r;
            ops[k] = m_preg(r, (m_role)p->role);
            if (p->role == M_USE) x.regs[r] = vk[k];
            if (p->role == M_USE && r >= 16 && is_packed_row(op)) x.hi[r - 16] = high[k];
        }
    unsigned n = d->nops;
    bool reads = d->flagfx == M_FL_READS || d->flagfx == M_FL_READS_WRITES;
    bool writes = d->flagfx == M_FL_WRITES || d->flagfx == M_FL_READS_WRITES;
    if (reads) ops[n++] = m_flags_use(g->fin);
    if (writes) ops[n++] = m_flags_def(g->fout);
    uint32_t at = M_NONE;
    OK(m_emit(&g->m, g->f, g->f->entry, op, w, cc, ops, n, M_NONE, &at));
    char what[64];
    snprintf(what, sizeof what, "%s%s.%u", d->name, (d->flags & M_IF_CC) ? t_x64_target()->ccnames[cc] : "", w * 8);
    run_case(g, m_func_inst(g->f, at), &x, what);
}

static bool is_shift(unsigned op) {
    return op == T_X64_SHL || op == T_X64_SHR || op == T_X64_SAR || op == T_X64_ROL || op == T_X64_ROR;
}

static bool is_float_row(unsigned op) { return op >= T_X64_FMOV && op <= T_X64_CVTSD2SS; }

/* A float of width fw for a register: an f32 carries other bits above it. */
static uint64_t fv(gen *g, unsigned fw, unsigned i) {
    if (fw == 8) return f64s[i % NF64];
    return f32s[i % NF32] | (filler(g->ncases, 9) & 0xffffffff00000000ull);
}

/* The cases of a float row in one form. */
static void float_cases(gen *g, unsigned op, unsigned w, const form *fm, const unsigned *uses, unsigned nu) {
    const m_instdesc *d = m_desc(t_x64_target(), op);
    unsigned fw = fwidth(op, w), nf = fw == 4 ? NF32 : NF64;
    uint64_t vk[8] = {0};
    if (op == T_X64_CMPS) { /* every predicate */
        for (unsigned p = 0; p < 8; p++)
            for (unsigned i = 0; i < nf; i++)
                for (unsigned j = i % 3; j < nf; j += 3) {
                    vk[uses[0]] = fv(g, fw, i);
                    vk[uses[1]] = fv(g, fw, j);
                    vk[uses[2]] = p;
                    one(g, op, w, 0, fm, vk, flagsets[(i + j) % 4]);
                }
        return;
    }
    if (nu == 2) { /* two floats: every pair, every value against itself in one register */
        for (unsigned i = 0; i < nf; i++)
            for (unsigned j = 0; j < nf; j++) {
                if (fm->same && j != i) continue;
                if (fm->kind[uses[1]] == M_OK_MEM && (i + j) % 3) continue;
                vk[uses[0]] = fv(g, fw, i);
                vk[uses[1]] = fv(g, fw, j);
                one(g, op, w, 0, fm, vk, flagsets[(i + j) % 4]);
            }
        return;
    }
    unsigned k = uses[0];
    if (d->ops[k].cls == M_RC_FLOAT) {
        for (unsigned i = 0; i < nf; i++) {
            vk[k] = fv(g, fw, i);
            one(g, op, w, 0, fm, vk, flagsets[i % 4]);
        }
        return;
    }
    for (unsigned i = 0; i < NVALS + NIEXTRA; i++) { /* an integer */
        vk[k] = i < NVALS ? vals[i] : ivals_extra[i - NVALS];
        one(g, op, w, 0, fm, vk, flagsets[i % 4]);
    }
}

/* The bytes of a lane of packed row op whose cases are pairs of lane values. */
static unsigned lane_bytes(unsigned op) {
    switch (op) {
    case T_X64_PADDB: case T_X64_PSUBB: case T_X64_PMINUB: case T_X64_PCMPEQB: case T_X64_PCMPGTB: case T_X64_PUNPCKLBW: return 1;
    case T_X64_PADDW: case T_X64_PSUBW: case T_X64_PMULLW: case T_X64_PCMPEQW: case T_X64_PCMPGTW: case T_X64_PUNPCKLWD:
    case T_X64_PSRLW: return 2;
    case T_X64_PADDD: case T_X64_PSUBD: case T_X64_PCMPEQD: case T_X64_PCMPGTD: case T_X64_PUNPCKLDQ: case T_X64_PSHUFD: return 4;
    case T_X64_ADDPS: case T_X64_SUBPS: case T_X64_MULPS: case T_X64_DIVPS: case T_X64_MINPS: case T_X64_MAXPS:
    case T_X64_SQRTPS: case T_X64_CMPPS: return 4;
    default: return 8;
    }
}

/* Value i of the list a lane of n bytes takes, for packed row op. */
static uint64_t lane_val(unsigned op, unsigned n, unsigned i, unsigned *count) {
    if (op >= T_X64_ADDPS) return *count = n == 4 ? NF32 : NF64, n == 4 ? f32s[i % NF32] : f64s[i % NF64];
    if (n == 1) return *count = 256, i & 0xff;
    return *count = NVALS, vals[i % NVALS];
}

/* The cases of a packed row in one form. */
static void packed_cases(gen *g, unsigned op, unsigned w, const form *fm, const unsigned *uses, unsigned nu) {
    const m_instdesc *d = m_desc(t_x64_target(), op);
    uint64_t vk[8] = {0};
    unsigned nimm = nu && d->ops[uses[nu - 1]].kinds == 1u << M_OK_IMM ? 1 : 0, nreg = nu - nimm;
    unsigned n = lane_bytes(op), nv = 1, imms_ = 1;
    (void)lane_val(op, n, 0, &nv);
    if (nimm) imms_ = op == T_X64_PSHUFD ? 256 : op == T_X64_PSRLW || op == T_X64_PSRLQ || op == T_X64_PSLLQ ? 66 : op == T_X64_PSRLDQ || op == T_X64_PSLLDQ ? 18 : 8;
    unsigned pairs = nreg == 0 ? 1 : nreg == 1 || fm->same || op == T_X64_PINSRW ? nv : nv * nv, lanes = 16 / n;
    if (op == T_X64_PSHUFD) pairs = lanes; /* the values move whole: one register of them */
    for (unsigned im = 0; im < imms_; im++)
        for (unsigned p = 0; p < pairs; p += lanes) {
            uint64_t a[2] = {0, 0}, b[2] = {0, 0};
            for (unsigned k = 0; k < lanes; k++) {
                unsigned q = (p + k) % pairs, i = pairs > nv ? q / nv : q, j = q % nv, c;
                uint64_t m = n == 8 ? ~0ull : (1ull << (8 * n)) - 1;
                a[k * n / 8] |= (lane_val(op, n, i, &c) & m) << (8 * n * k % 64);
                b[k * n / 8] |= (lane_val(op, n, j, &c) & m) << (8 * n * k % 64);
            }
            if (nreg > 0) vk[uses[0]] = a[0], high[uses[0]] = a[1];
            if (nreg > 1) vk[uses[1]] = fm->same ? a[0] : b[0], high[uses[1]] = fm->same ? a[1] : b[1];
            if (nimm) vk[uses[nu - 1]] = im;
            one(g, op, w, 0, fm, vk, flagsets[(im + p) % 4]);
        }
}

static void row(gen *g, unsigned op) {
    const m_instdesc *d = m_desc(t_x64_target(), op);
    if (d->flags & (M_IF_TERM | M_IF_COND | M_IF_CALL) || op == T_X64_PUSH || op == T_X64_POP) return;
    /* the use positions */
    unsigned uses[4], nu = 0;
    for (unsigned k = 0; k < d->nops; k++)
        if (d->ops[k].role == M_USE) uses[nu++] = k;
    for (unsigned wi = 0; wi < 5; wi++) {
        unsigned w = 1u << wi;
        if (!(d->widths & (1u << wi))) continue;
        /* forms: each position in a register where it takes one (else the one kind it takes);
         * then each other memory position; an immediate last use; one register for both uses */
        form base = {{0}, false}, forms[8];
        unsigned nf = 0;
        for (unsigned k = 0; k < d->nops; k++) {
            unsigned kinds = d->ops[k].kinds;
            base.kind[k] = kinds & (1u << M_OK_REG) ? M_OK_REG : kinds & (1u << M_OK_IMM) ? M_OK_IMM : M_OK_MEM;
        }
        forms[nf++] = base;
        for (unsigned k = 0; k < d->nops; k++)
            if ((d->ops[k].kinds & (1u << M_OK_MEM)) && base.kind[k] == M_OK_REG) {
                bool other = false; /* x86 takes one memory operand */
                for (unsigned j = 0; j < d->nops; j++) other |= base.kind[j] == M_OK_MEM;
                if (other) continue;
                forms[nf] = base;
                forms[nf++].kind[k] = M_OK_MEM;
            }
        if (nu && (d->ops[uses[nu - 1]].kinds & (1u << M_OK_IMM)) && base.kind[uses[nu - 1]] == M_OK_REG) {
            forms[nf] = base;
            forms[nf++].kind[uses[nu - 1]] = M_OK_IMM;
        }
        if (nu == 2 && d->ops[uses[0]].fixed == M_P_NONE && d->ops[uses[1]].fixed == M_P_NONE &&
            base.kind[uses[0]] == M_OK_REG && base.kind[uses[1]] == M_OK_REG) {
            forms[nf] = base;
            forms[nf++].same = true;
        }
        for (unsigned fi = 0; fi < nf; fi++) {
            const form *fm = &forms[fi];
            uint64_t vk[8] = {0};
            if (is_packed_row(op)) {
                packed_cases(g, op, w, fm, uses, nu);
                continue;
            }
            if (is_float_row(op)) {
                float_cases(g, op, w, fm, uses, nu);
                continue;
            }
            if (d->flags & M_IF_CC) { /* every condition code under every flag combination */
                for (unsigned cc = 0; cc < T_NCC; cc++)
                    for (unsigned fl = 0; fl < 32; fl++) {
                        uint64_t f = ((fl & 1) ? T_CF : 0) | ((fl & 2) ? T_PF : 0) | ((fl & 4) ? T_ZF : 0) |
                                     ((fl & 8) ? T_SF : 0) | ((fl & 16) ? T_OF : 0);
                        for (unsigned u = 0; u < nu; u++) vk[uses[u]] = few[(fl + 3 * u) % NFEW];
                        one(g, op, w, cc, fm, vk, f);
                    }
                continue;
            }
            if (nu == 0 || op == T_X64_MOVABS) {
                for (unsigned i = 0; i < NVALS; i++) {
                    vk[1] = vals[i];
                    one(g, op, w, 0, fm, vk, flagsets[i % 4]);
                }
                continue;
            }
            if (nu == 1) {
                unsigned k = uses[0];
                if (fm->kind[k] == M_OK_IMM) {
                    for (unsigned i = 0; i < NIMMS; i++)
                        if (imm_fits(imms[i], w)) {
                            vk[k] = (uint64_t)imms[i];
                            one(g, op, w, 0, fm, vk, flagsets[i % 4]);
                        }
                    continue;
                }
                for (unsigned i = 0; i < NVALS; i++) {
                    vk[k] = vals[i];
                    one(g, op, w, 0, fm, vk, flagsets[i % 4]);
                }
                continue;
            }
            if (op == T_X64_SHLD || op == T_X64_SHRD) { /* dst, src, count */
                for (unsigned i = 0; i < NFEW; i++)
                    for (unsigned j = 0; j < NCOUNTS; j++) {
                        vk[uses[0]] = few[i];
                        vk[uses[1]] = vals[(3 * i + j) % NVALS];
                        vk[uses[2]] = counts[j];
                        one(g, op, w, 0, fm, vk, flagsets[j % 4]);
                    }
                continue;
            }
            if (op == T_X64_CMPXCHG) { /* new, rax, memory: equal at the width half the time */
                for (unsigned i = 0; i < NFEW; i++)
                    for (unsigned j = 0; j < NVALS; j++) {
                        vk[uses[0]] = few[i];
                        vk[uses[1]] = vals[j];
                        vk[uses[2]] = j % 2 ? vals[j] ^ (~0ull << (w * 8 - 1) << 1) : few[(i + j) % NFEW];
                        one(g, op, w, 0, fm, vk, flagsets[(i + j) % 4]);
                    }
                continue;
            }
            if (op == T_X64_DIV || op == T_X64_IDIV) { /* rax, rdx, divisor */
                static const uint64_t hi[] = {0, ~0ull, 1, 0x80};
                for (unsigned i = 0; i < NFEW; i++)
                    for (unsigned h = 0; h < 4; h++)
                        for (unsigned j = 0; j < NFEW; j++) {
                            vk[uses[0]] = few[i];
                            vk[uses[1]] = hi[h];
                            vk[uses[2]] = few[j] ? few[j] : 3;
                            if (h == 0 && j == 0) vk[uses[2]] = 0; /* one division by zero */
                            one(g, op, w, 0, fm, vk, flagsets[j % 4]);
                        }
                continue;
            }
            /* two uses */
            unsigned k0 = uses[0], k1 = uses[1];
            bool carry = op == T_X64_ADC || op == T_X64_SBB;
            if (is_shift(op)) {
                for (unsigned i = 0; i < NFEW; i++)
                    for (unsigned j = 0; j < NCOUNTS; j++) {
                        vk[k0] = few[i];
                        vk[k1] = counts[j];
                        one(g, op, w, 0, fm, vk, flagsets[j % 4]);
                    }
                continue;
            }
            if (fm->kind[k1] == M_OK_IMM) {
                for (unsigned i = 0; i < NFEW; i++)
                    for (unsigned j = 0; j < NIMMS; j++) {
                        if (!imm_fits(imms[j], op == T_X64_IMUL3 ? (w < 4 ? w : 4) : w)) continue;
                        vk[k0] = few[i];
                        vk[k1] = (uint64_t)imms[j];
                        one(g, op, w, 0, fm, vk, carry ? ((i + j) & 1 ? T_CF : 0) : flagsets[j % 4]);
                    }
                continue;
            }
            for (unsigned i = 0; i < NVALS; i += fm->same ? 1 : 2)
                for (unsigned j = 0; j < NFEW; j++) {
                    vk[k0] = vals[i];
                    vk[k1] = fm->same ? vals[i] : few[j];
                    one(g, op, w, 0, fm, vk, carry ? ((i + j) & 1 ? T_CF : 0) : flagsets[(i + j) % 4]);
                    if (fm->same) break;
                }
        }
    }
}

#ifndef LW_CPU_RUN
static const char *const regnames[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                         "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};

static void emit_head(FILE *o) {
    fprintf(o, "\t.text\n\t.globl lw_cpu_go\nlw_cpu_go:\n");
    fprintf(o, "\tpushq %%rbx\n\tpushq %%rbp\n\tpushq %%r12\n\tpushq %%r13\n\tpushq %%r14\n\tpushq %%r15\n");
    fprintf(o, "\tmovq %%rdi, lw_cpu_target(%%rip)\n\tpushq lw_cpu_in+128(%%rip)\n\tpopfq\n");
    for (unsigned r = 0; r < 16; r++) fprintf(o, "\tmovups lw_cpu_in+%u(%%rip), %%xmm%u\n", 8 * (18 + 2 * r), r);
    for (unsigned r = 0; r < 16; r++)
        if (r != T_RSP) fprintf(o, "\tmovq lw_cpu_in+%u(%%rip), %%%s\n", 8 * r, regnames[r]);
    fprintf(o, "\tjmp *lw_cpu_target(%%rip)\nlw_cpu_back:\n\tpushfq\n\tpopq lw_cpu_out+128(%%rip)\n");
    for (unsigned r = 0; r < 16; r++)
        if (r != T_RSP) fprintf(o, "\tmovq %%%s, lw_cpu_out+%u(%%rip)\n", regnames[r], 8 * r);
    for (unsigned r = 0; r < 16; r++) fprintf(o, "\tmovups %%xmm%u, lw_cpu_out+%u(%%rip)\n", r, 8 * (18 + 2 * r));
    fprintf(o, "\tpopq %%r15\n\tpopq %%r14\n\tpopq %%r13\n\tpopq %%r12\n\tpopq %%rbp\n\tpopq %%rbx\n\tret\n");
}

static void emit_tail(FILE *o, long n) {
    /* each object 64-byte aligned: C may assume an array of 16 bytes or more is 16-aligned */
    fprintf(o, "\t.data\n\t.p2align 6\n\t.globl lw_cpu_in\nlw_cpu_in:\n\t.zero 400\n\t.p2align 6\n\t.globl lw_cpu_out\nlw_cpu_out:\n\t.zero 400\n");
    fprintf(o, "\t.p2align 6\nlw_cpu_target:\n\t.quad 0\n\t.p2align 6\n\t.globl lw_cpu_mem\nlw_cpu_mem:\n\t.zero %d\n", MEMSIZE);
    fprintf(o, "\t.section .data.rel.ro,\"aw\"\n\t.p2align 3\n\t.globl lw_cpu_cases\nlw_cpu_cases:\n");
    for (long i = 0; i < n; i++) fprintf(o, "\t.quad lw_case_%ld\n", i);
    fprintf(o, "\t.globl lw_cpu_ncases\nlw_cpu_ncases:\n\t.quad %ld\n", n);
    fprintf(o, "\t.section .note.GNU-stack,\"\",@progbits\n");
}
#endif

int main(int argc, char **argv) {
    gen g = {0};
#ifdef LW_CPU_RUN
    (void)argc;
    (void)argv;
    struct sigaction sa = {0};
    sa.sa_handler = on_fpe;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_NODEFER;
    CHECK(sigaction(SIGFPE, &sa, nullptr) == 0);
#else
    if (argc != 3 || strcmp(argv[1], "--emit") != 0) {
        fprintf(stderr, "usage: x64_cpu_gen --emit OUT.s\n");
        return 2;
    }
    g.emit = fopen(argv[2], "wb");
    if (!g.emit) {
        perror(argv[2]);
        return 1;
    }
    emit_head(g.emit);
#endif
    g_arena_init(&g.a, 0);
    OK(m_mod_init(&g.m, t_x64_target()));
    uint32_t s;
    OK(m_mod_sym(&g.m, "lw_cpu", 6, M_SK_FUNC, &s));
    OK(m_func_new(&g.m, s, &g.f));
    OK(m_vreg_new(&g.m, g.f, M_RC_FLAGS, 0, &g.fin));
    OK(m_vreg_new(&g.m, g.f, M_RC_FLAGS, 0, &g.fout));
    unsigned rows = 0;
    for (unsigned op = M_OP_TARGET; op < T_X64_END; op++) {
        long before = g.ncases;
        row(&g, op);
        if (g.ncases > before) rows++;
    }
#ifdef LW_CPU_RUN
    CHECK((uint64_t)g.ncases == lw_cpu_ncases);
    printf("x64_cpu: %ld cases over %u rows agree with the CPU (%ld division faults among them)\n", g.ncases, rows, g.nfaults);
    printf("x64_cpu: %ld checks, %d failures\n", checks, failures);
#else
    emit_tail(g.emit, g.ncases);
    CHECK(fclose(g.emit) == 0);
    printf("x64_cpu_gen: %ld cases over %u rows written to %s\n", g.ncases, rows, argv[2]);
#endif
    m_mod_free(&g.m);
    g_arena_free(&g.a);
    return failures ? 1 : 0;
}
