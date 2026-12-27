/* x64_test.c - every form of every row of the x86-64 table, as text two assemblers take.
 *
 *   x64_test OUT.s   builds, for each row, each width it allows and each operand kind each
 *                    position takes, allocated M-IR instructions over awkward registers
 *                    (sil, dil, r8b - r15b, spl, rsp and r12 as a base, rbp and r13 as a base
 *                    with no displacement) and memory forms (base, base + index * scale + disp,
 *                    pc-relative, an extern through @GOTPCREL); checks each against the M-IR
 *                    verifier (the table and the verifier must agree); writes their AT&T text
 *                    to OUT.s, one function per row. tests/x64_asm.sh assembles it twice.
 */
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
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
        }                                                                                   \
    } while (0)
#define OK(e) CHECK((e) == G_OK)

static const unsigned awkward[] = {T_RAX, T_RSI, T_RDI, T_RSP, T_RBP, T_R8, T_R12, T_R13, T_R15, T_RBX};
#define NAWK (sizeof awkward / sizeof awkward[0])
static const unsigned xmms[] = {T_XMM0, T_XMM0 + 7, T_XMM0 + 8, T_XMM15, T_XMM0 + 3};
#define NXMM (sizeof xmms / sizeof xmms[0])

typedef struct {
    m_mod *m;
    m_func *f;
    uint32_t data, ext; /* a local data symbol and an extern */
    long forms;
} ctx;

/* Memory forms, chosen by n. */
static m_opnd memform(ctx *c, unsigned n) {
    m_mem x = {M_NONE, M_NONE, 1, 1, 1, 0, 0, M_NONE, M_NONE};
    switch (n % 8) {
    case 0: x.base = T_RAX; break;
    case 1: x.base = T_RSP; x.disp = 8; break;
    case 2: x.base = T_RBP; break;
    case 3: x.base = T_R13; break;
    case 4: x.base = T_R12; x.index = T_R9; x.scale = 4; x.disp = -128; break;
    case 5: x.base = T_RSI; x.index = T_R15; x.scale = 8; x.disp = 0x7fffffff; break;
    case 6: x.sym = c->data; x.disp = 16; break;
    default: x.base = T_RDI; x.index = T_RAX; x.scale = 2; x.disp = -0x80000000; break;
    }
    uint32_t i = M_NONE;
    OK(m_mem_new(c->m, c->f, &x, &i));
    return m_memop(i);
}

static int64_t immform(unsigned width, unsigned n) {
    static const int64_t i8[] = {0, 1, -1, 127, -128};
    static const int64_t i16[] = {0, -1, 32767, -32768, 255};
    static const int64_t i32[] = {0, -1, 0x7fffffff, -0x7fffffff - 1, 255};
    const int64_t *t = width == 1 ? i8 : width == 2 ? i16 : i32;
    return t[n % 5];
}

/* The largest immediate a packed row takes, 0 for the other rows. */
static int64_t packed_imm(unsigned op) {
    switch (op) {
    case T_X64_CMPPS: case T_X64_CMPPD: case T_X64_PEXTRW: case T_X64_PINSRW: return 7;
    case T_X64_PSRLDQ: case T_X64_PSLLDQ: return 15;
    case T_X64_PSRLW: case T_X64_PSRLQ: case T_X64_PSLLQ: return 63;
    case T_X64_PSHUFD: return 255;
    default: return 0;
    }
}

static void emit(ctx *c, unsigned op, unsigned width, unsigned cc, m_opnd *ops, uint32_t n) {
    OK(m_emit(c->m, c->f, c->f->entry, op, width, cc, ops, n, M_NONE, nullptr));
    c->forms++;
}

/* Fills the operands of a row for form n: each register position takes an awkward register
 * (fixed positions their register), kinds vary with n. Uses are filled before defs, since a
 * def may take the register of a later use (xchg). Returns false when the row cannot be
 * shown in form n (two memory operands). */
static bool fill(ctx *c, const m_instdesc *d, unsigned width, unsigned n, m_opnd *ops) {
    unsigned nmem = 0;
    unsigned regs[8] = {0};
    for (int pass = 0; pass < 2; pass++)
        for (unsigned k = 0; k < d->nops; k++) {
            const m_opdesc *p = &d->ops[k];
            if ((p->role == M_DEF) != (pass == 1)) continue;
            unsigned choice = (n >> (2 * k)) & 3, avail[M_OK_COUNT], na = 0;
            for (unsigned kind = 0; kind < M_OK_COUNT; kind++)
                if (p->kinds & (1u << kind)) avail[na++] = kind;
            unsigned kind = avail[choice % na];
            if (p->reuse != M_P_NONE && kind == M_OK_REG) {
                regs[k] = regs[p->reuse];
                ops[k] = m_preg(regs[k], M_DEF);
                continue;
            }
            switch (kind) {
            case M_OK_REG:
                regs[k] = p->fixed != M_P_NONE      ? p->fixed
                          : p->cls == M_RC_FLOAT ? xmms[(n + 3 * k) % NXMM]
                                                 : awkward[(n + 3 * k) % NAWK];
                ops[k] = m_preg(regs[k], (m_role)p->role);
                break;
            case M_OK_IMM: {
                const m_target *t = c->m->target;
                bool shift = p->fixed == T_RCX;
                int64_t most = packed_imm(M_OP_TARGET + (unsigned)(d - t->insts));
                int64_t v = most ? (int64_t)(n * 37) & most
                            : d == &t->insts[T_X64_MOVABS - M_OP_TARGET] ? (int64_t)0x8000000000000001ull
                            : d == &t->insts[T_X64_CMPS - M_OP_TARGET] ? (int64_t)(n % 8) /* a predicate */
                            : shift ? (int64_t)(n % 5 == 4 ? 255 : (n % 5) * 7)
                                    : immform(width, n);
                ops[k] = m_imm(v);
                break;
            }
            case M_OK_MEM:
                if (++nmem > 1) return false;
                ops[k] = memform(c, n + k);
                break;
            case M_OK_BLOCK: ops[k] = m_blockop(c->f->entry, M_NONE, 0); break;
            case M_OK_SYM: ops[k] = m_symop(n % 2 ? c->ext : c->data); break;
            default: return false;
            }
        }
    return true;
}

/* A flags writer (cmp) for a reading row; returns the flags value. */
static uint32_t flags_for(ctx *c, uint32_t block) {
    uint32_t fl = M_NONE;
    OK(m_vreg_new(c->m, c->f, M_RC_FLAGS, 0, &fl));
    m_opnd cmp[] = {m_preg(T_RAX, M_USE), m_imm(0), m_flags_def(fl)};
    OK(m_emit(c->m, c->f, block, T_X64_CMP, 8, 0, cmp, 3, M_NONE, nullptr));
    return fl;
}

/* ---- the spelling of each text shape, written by hand ----------------------------------- */

typedef struct {
    m_mod *m;
    m_func *f;
    uint32_t data, ext, fn;
    g_arena *a;
} sp;

static m_opnd R(unsigned r) { return m_preg(r, M_USE); }
static m_opnd D(unsigned r) { return m_preg(r, M_DEF); }
static m_opnd MEMX(sp *x, uint32_t base, uint32_t index, unsigned scale, int32_t disp, uint32_t sym) {
    m_mem v = {base, index, 1, 1, (uint8_t)scale, 0, disp, sym, M_NONE};
    uint32_t i = M_NONE;
    OK(m_mem_new(x->m, x->f, &v, &i));
    return m_memop(i);
}
#define N M_NONE

/* want == nullptr: the writer must refuse the instruction */
static void spelled(sp *x, int line, unsigned op, unsigned width, unsigned cc, const char *want, uint32_t n,
                    const m_opnd *ops) {
    uint32_t at = M_NONE;
    OK(m_emit(x->m, x->f, x->f->entry, op, width, cc, ops, n, M_NONE, &at));
    g_memsink got;
    g_memsink_init(&got, x->a);
    g_err e = t_x64_inst_text(x->m, x->f, 2, m_func_inst(x->f, at), &got.sink);
    bool ok = want ? e == G_OK && got.len == strlen(want) && memcmp(got.data, want, got.len) == 0
                   : e == G_ERR_INVALID_ARG;
    CHECK(ok);
    if (!ok)
        fprintf(stderr, "x64_test: line %d: want '%s', got '%.*s' (%s)\n", line, want ? want : "(refused)",
                (int)got.len, got.data, g_err_name(e));
}
#define SP(op, w, cc, want, ...)                                                            \
    do {                                                                                    \
        const m_opnd ops_[] = {__VA_ARGS__};                                                \
        spelled(&x, __LINE__, T_X64_##op, w, cc, want, sizeof ops_ / sizeof ops_[0], ops_);  \
    } while (0)
#define SP0(op, want) spelled(&x, __LINE__, T_X64_##op, 0, 0, want, 0, nullptr)

/* M-IR order is defs first, then uses; AT&T puts the source first. Each line here is what
 * the instruction means, so a writer that swaps a direction or a mnemonic fails. */
static void test_spelled(const m_target *t, g_arena *a) {
    m_mod m;
    OK(m_mod_init(&m, t));
    sp x = {&m, nullptr, N, N, N, a};
    OK(m_mod_sym(&m, "lw_data", 7, M_SK_DATA, &x.data));
    OK(m_mod_sym(&m, "lw_ext", 6, M_SK_EXTERN, &x.ext));
    OK(m_mod_sym(&m, "lw_fn", 5, M_SK_FUNC, &x.fn));
    OK(m_func_new(&m, x.fn, &x.f));
    /* moves: dst <- src */
    SP(MOV, 8, 0, "movq 8(%rbx,%rcx,4), %rax", D(T_RAX), MEMX(&x, T_RBX, T_RCX, 4, 8, N));
    SP(MOV, 4, 0, "movl %esi, 16(%rsp)", MEMX(&x, T_RSP, N, 1, 16, N), R(T_RSI));
    SP(MOV, 1, 0, "movb $-1, %sil", D(T_RSI), m_imm(-1));
    SP(MOV, 8, 0, "movq 16(,%rcx,8), %rdx", D(T_RDX), MEMX(&x, N, T_RCX, 8, 16, N));
    SP(MOV, 8, 0, "movq 4096, %rax", D(T_RAX), MEMX(&x, N, N, 1, 4096, N));
    SP(MOV, 4, 0, "movl lw_data-4(%rip), %eax", D(T_RAX), MEMX(&x, N, N, 1, -4, x.data));
    SP(MOV, 8, 0, "movq lw_ext@GOTPCREL(%rip), %r12", D(T_R12), MEMX(&x, N, N, 1, 0, x.ext));
    SP(MOVABS, 8, 0, "movabsq $-9223372036854775807, %rax", D(T_RAX), m_imm(INT64_MIN + 1));
    SP(MOVZB, 4, 0, "movzbl %cl, %eax", D(T_RAX), R(T_RCX));
    SP(MOVZW, 8, 0, "movzwq %r13w, %r8", D(T_R8), R(T_R13));
    SP(MOVSB, 2, 0, "movsbw %dil, %bx", D(T_RBX), R(T_RDI));
    SP(MOVSW, 8, 0, "movswq (%rdi), %r9", D(T_R9), MEMX(&x, T_RDI, N, 1, 0, N));
    SP(MOVSL, 8, 0, "movslq %edx, %rax", D(T_RAX), R(T_RDX));
    SP(LEA, 8, 0, "leaq lw_data+16(%rip), %rax", D(T_RAX), MEMX(&x, N, N, 1, 16, x.data));
    SP(LEA, 8, 0, "movq lw_ext@GOTPCREL(%rip), %rbx", D(T_RBX), MEMX(&x, N, N, 1, 0, x.ext)); /* an extern's address */
    SP(LEA, 4, 0, "leal -3(%r13,%r12,2), %ecx", D(T_RCX), MEMX(&x, T_R13, T_R12, 2, -3, N));
    /* two-address: dst = dst op src */
    SP(SUB, 8, 0, "subq %rcx, %rax", D(T_RAX), R(T_RAX), R(T_RCX));
    SP(SUB, 4, 0, "subl $5, %edx", D(T_RDX), R(T_RDX), m_imm(5));
    SP(SBB, 2, 0, "sbbw (%rbp), %r8w", D(T_R8), R(T_R8), MEMX(&x, T_RBP, N, 1, 0, N));
    SP(AND, 1, 0, "andb $15, %r15b", D(T_R15), R(T_R15), m_imm(15));
    SP(IMUL, 8, 0, "imulq (%rsi), %rax", D(T_RAX), R(T_RAX), MEMX(&x, T_RSI, N, 1, 0, N));
    SP(NEG, 8, 0, "negq %rdx", D(T_RDX), R(T_RDX));
    SP(NOT, 2, 0, "notw %r10w", D(T_R10), R(T_R10));
    SP(BSWAP, 4, 0, "bswapl %esi", D(T_RSI), R(T_RSI));
    /* comparisons: flags of op0 - op1 (cmp) or op0 & op1 (test) */
    SP(CMP, 8, 0, "cmpq %rcx, %rax", R(T_RAX), R(T_RCX));
    SP(CMP, 4, 0, "cmpl $7, (%r13)", MEMX(&x, T_R13, N, 1, 0, N), m_imm(7));
    SP(CMP, 8, 0, "cmpq 8(%rsp), %rbx", R(T_RBX), MEMX(&x, T_RSP, N, 1, 8, N));
    SP(TEST, 1, 0, "testb %bl, %al", R(T_RAX), R(T_RBX));
    /* three-operand multiply: dst = src * imm */
    SP(IMUL3, 4, 0, "imull $12, 4(%rdi), %ecx", D(T_RCX), MEMX(&x, T_RDI, N, 1, 4, N), m_imm(12));
    /* one operand */
    SP(MUL1, 8, 0, "mulq %rbx", D(T_RAX), D(T_RDX), R(T_RAX), R(T_RBX));
    SP(IMUL1, 4, 0, "imull %r9d", D(T_RAX), D(T_RDX), R(T_RAX), R(T_R9));
    SP(DIV, 8, 0, "divq %rcx", D(T_RAX), D(T_RDX), R(T_RAX), R(T_RDX), R(T_RCX));
    SP(IDIV, 4, 0, "idivl 8(%rsp)", D(T_RAX), D(T_RDX), R(T_RAX), R(T_RDX), MEMX(&x, T_RSP, N, 1, 8, N));
    SP(CXX, 8, 0, "cqto", D(T_RDX), R(T_RAX));
    SP(CXX, 4, 0, "cltd", D(T_RDX), R(T_RAX));
    SP(CXX, 2, 0, "cwtd", D(T_RDX), R(T_RAX));
    SP(PUSH, 8, 0, "pushq $1", m_imm(1));
    SP(PUSH, 8, 0, "pushq %r12", R(T_R12));
    SP(POP, 8, 0, "popq %r12", D(T_R12));
    SP(POP, 8, 0, "popq 8(%rsp)", MEMX(&x, T_RSP, N, 1, 8, N));
    /* shifts: dst = dst shift count */
    SP(SHL, 8, 0, "shlq %cl, %rax", D(T_RAX), R(T_RAX), R(T_RCX));
    SP(SAR, 4, 0, "sarl $3, %r10d", D(T_R10), R(T_R10), m_imm(3));
    SP(ROR, 2, 0, "rorw $1, %bx", D(T_RBX), R(T_RBX), m_imm(1));
    SP(SHR, 1, 0, "shrb %cl, %sil", D(T_RSI), R(T_RSI), R(T_RCX));
    SP(BSR, 8, 0, "bsrq (%rdi), %rax", D(T_RAX), MEMX(&x, T_RDI, N, 1, 0, N));
    SP(BSF, 2, 0, "bsfw %cx, %dx", D(T_RDX), R(T_RCX));
    /* condition codes: setcc dst; cmovcc: dst = cc ? op2 : op1 */
    SP(SETCC, 1, T_CC_L, "setl %dil", D(T_RDI));
    SP(SETCC, 1, T_CC_BE, "setbe %r8b", D(T_R8));
    SP(CMOVCC, 8, T_CC_A, "cmovaq (%rbx), %rax", D(T_RAX), R(T_RAX), MEMX(&x, T_RBX, N, 1, 0, N));
    SP(CMOVCC, 4, T_CC_GE, "cmovgel %ecx, %edx", D(T_RDX), R(T_RDX), R(T_RCX));
    SP(XCHG, 8, 0, "xchgq %rcx, %rax", D(T_RAX), D(T_RCX), R(T_RAX), R(T_RCX));
    /* 128-bit shifts: shld count, src, dst */
    SP(SHLD, 8, 0, "shldq %cl, %rsi, %rax", D(T_RAX), R(T_RAX), R(T_RSI), R(T_RCX));
    SP(SHRD, 8, 0, "shrdq $5, %r12, %r9", D(T_R9), R(T_R9), R(T_R12), m_imm(5));
    /* atomics: the register gets the memory's old value */
    SP(XCHGM, 2, 0, "xchgw %si, (%rax)", D(T_RSI), R(T_RSI), MEMX(&x, T_RAX, N, 1, 0, N));
    SP(XADD, 4, 0, "lock xaddl %ecx, -8(%rdx)", D(T_RCX), R(T_RCX), MEMX(&x, T_RDX, N, 1, -8, N));
    SP(CMPXCHG, 1, 0, "lock cmpxchgb %bl, lw_data(%rip)", D(T_RAX), R(T_RBX), R(T_RAX), MEMX(&x, N, N, 1, 0, x.data));
    /* control: labels are .L<function>_<block>; externs are called through the PLT */
    SP(JCC, 0, T_CC_NE, "jne .L2_3", m_blockop(3, N, 0));
    SP(JCC, 0, T_CC_O, "jo .L2_0", m_blockop(0, N, 0));
    SP(JMP, 0, 0, "jmp .L2_1", m_blockop(1, N, 0));
    SP(CALL, 0, 0, "call lw_ext@PLT", m_symop(x.ext));
    SP(CALL, 0, 0, "call lw_fn", m_symop(x.fn));
    SP(TAILJMP, 0, 0, "jmp lw_fn@PLT", m_symop(x.fn)); /* a tail call: through the PLT, as a call */
    SP(TAILJMP, 0, 0, "jmp lw_ext@PLT", m_symop(x.ext));
    SP(CALLR, 0, 0, "call *%r11", R(T_R11));
    SP0(RET, "ret");
    SP0(UD2, "ud2");
    SP0(MFENCE, "mfence");
    /* scalar SSE: dst = dst op src; the suffix is the float's (ss, sd) */
#define X(k) (T_XMM0 + (k))
    SP(FMOV, 8, 0, "movsd %xmm1, %xmm0", D(X(0)), R(X(1)));
    SP(FMOV, 4, 0, "movss 8(%rsp), %xmm15", D(X(15)), MEMX(&x, T_RSP, N, 1, 8, N));
    SP(FMOV, 8, 0, "movsd %xmm7, -16(%rbp)", MEMX(&x, T_RBP, N, 1, -16, N), R(X(7)));
    SP(MOVGX, 8, 0, "movq %rax, %xmm3", D(X(3)), R(T_RAX));
    SP(MOVGX, 4, 0, "movd %r9d, %xmm0", D(X(0)), R(T_R9));
    SP(MOVXG, 8, 0, "movq %xmm8, %rsi", D(T_RSI), R(X(8)));
    SP(MOVXG, 4, 0, "movd %xmm2, %eax", D(T_RAX), R(X(2)));
    SP(FSUB, 8, 0, "subsd %xmm1, %xmm0", D(X(0)), R(X(0)), R(X(1)));
    SP(FDIV, 4, 0, "divss (%rdi), %xmm9", D(X(9)), R(X(9)), MEMX(&x, T_RDI, N, 1, 0, N));
    SP(FMIN, 8, 0, "minsd %xmm4, %xmm5", D(X(5)), R(X(5)), R(X(4)));
    SP(FMAX, 4, 0, "maxss %xmm4, %xmm5", D(X(5)), R(X(5)), R(X(4)));
    SP(FSQRT, 8, 0, "sqrtsd %xmm6, %xmm2", D(X(2)), R(X(6)));
    SP(UCOMIS, 8, 0, "ucomisd %xmm1, %xmm0", R(X(0)), R(X(1))); /* flags of xmm0 against xmm1 */
    SP(UCOMIS, 4, 0, "ucomiss 4(%rax), %xmm3", R(X(3)), MEMX(&x, T_RAX, N, 1, 4, N));
    SP(CMPS, 8, 0, "cmpsd $3, %xmm1, %xmm0", D(X(0)), R(X(0)), R(X(1)), m_imm(3)); /* unord */
    SP(CMPS, 4, 0, "cmpss $1, %xmm2, %xmm0", D(X(0)), R(X(0)), R(X(2)), m_imm(1)); /* lt */
    SP(ANDP, 8, 0, "andpd %xmm1, %xmm0", D(X(0)), R(X(0)), R(X(1)));
    SP(ANDNP, 4, 0, "andnps %xmm1, %xmm0", D(X(0)), R(X(0)), R(X(1))); /* dst = ~dst & src */
    SP(XORP, 8, 0, "xorpd %xmm15, %xmm14", D(X(14)), R(X(14)), R(X(15)));
    SP(CVTTSD2SI, 8, 0, "cvttsd2siq %xmm0, %rax", D(T_RAX), R(X(0)));
    SP(CVTTSS2SI, 4, 0, "cvttss2sil (%rsi), %ecx", D(T_RCX), MEMX(&x, T_RSI, N, 1, 0, N));
    SP(CVTSI2SD, 8, 0, "cvtsi2sdq %rdx, %xmm1", D(X(1)), R(T_RDX));
    SP(CVTSI2SS, 4, 0, "cvtsi2ssl 8(%rsp), %xmm1", D(X(1)), MEMX(&x, T_RSP, N, 1, 8, N));
    SP(CVTSS2SD, 8, 0, "cvtss2sd %xmm3, %xmm4", D(X(4)), R(X(3)));
    SP(CVTSD2SS, 4, 0, "cvtsd2ss (%rbx), %xmm4", D(X(4)), MEMX(&x, T_RBX, N, 1, 0, N));
    SP(FADD, 8, 0, nullptr, D(T_RAX), R(T_RAX), R(T_RCX));                /* integer registers */
    SP(MOVGX, 8, 0, nullptr, D(X(1)), R(X(2)));                           /* an xmm where a gpr goes */
    /* packed: the whole register, lanes by the mnemonic; dst = dst op src */
    SP(FMOV, 16, 0, "movups %xmm1, %xmm0", D(X(0)), R(X(1)));
    SP(FMOV, 16, 0, "movups 8(%rsp), %xmm15", D(X(15)), MEMX(&x, T_RSP, N, 1, 8, N));
    SP(FMOV, 16, 0, "movups %xmm7, -16(%rbp)", MEMX(&x, T_RBP, N, 1, -16, N), R(X(7)));
    SP(PSUBD, 16, 0, "psubd %xmm1, %xmm0", D(X(0)), R(X(0)), R(X(1)));
    SP(PCMPGTB, 16, 0, "pcmpgtb %xmm9, %xmm0", D(X(0)), R(X(0)), R(X(9))); /* dst > src */
    SP(PANDN, 16, 0, "pandn %xmm1, %xmm0", D(X(0)), R(X(0)), R(X(1)));     /* dst = ~dst & src */
    SP(ANDP, 16, 0, "andps %xmm1, %xmm0", D(X(0)), R(X(0)), R(X(1)));
    SP(PUNPCKLBW, 16, 0, "punpcklbw %xmm2, %xmm1", D(X(1)), R(X(1)), R(X(2)));
    SP(PSRLQ, 16, 0, "psrlq $32, %xmm3", D(X(3)), R(X(3)), m_imm(32));
    SP(PSLLDQ, 16, 0, "pslldq $5, %xmm3", D(X(3)), R(X(3)), m_imm(5));
    SP(PSHUFD, 16, 0, "pshufd $238, %xmm3, %xmm12", D(X(12)), R(X(3)), m_imm(238));
    SP(PEXTRW, 4, 0, "pextrw $7, %xmm3, %r9d", D(T_R9), R(X(3)), m_imm(7));
    SP(PINSRW, 16, 0, "pinsrw $2, %eax, %xmm3", D(X(3)), R(X(3)), R(T_RAX), m_imm(2));
    SP(SUBPD, 16, 0, "subpd %xmm1, %xmm0", D(X(0)), R(X(0)), R(X(1)));
    SP(SQRTPS, 16, 0, "sqrtps %xmm1, %xmm0", D(X(0)), R(X(1)));
    SP(CMPPS, 16, 0, "cmpps $1, %xmm2, %xmm0", D(X(0)), R(X(0)), R(X(2)), m_imm(1)); /* lt */
    SP(VZERO, 16, 0, "pxor %xmm4, %xmm4", D(X(4)));
    SP(VONES, 16, 0, "pcmpeqd %xmm8, %xmm8", D(X(8)));
    SP(PADDB, 16, 0, nullptr, D(X(0)), R(X(0)), R(T_RAX));                /* a gpr where an xmm goes */
#undef X
    /* refused: what would assemble but mean something else, or not assemble at all */
    SP(LEA, 4, 0, nullptr, D(T_RAX), MEMX(&x, N, N, 1, 0, x.ext));        /* half an extern's address */
    SP(LEA, 8, 0, nullptr, D(T_RAX), MEMX(&x, N, N, 1, 8, x.ext));        /* past an extern: the GOT has no displacement */
    SP(ADD, 8, 0, nullptr, D(T_RAX), R(T_RAX), MEMX(&x, N, N, 1, 0, x.ext));
    SP(MOV, 4, 0, nullptr, D(T_RAX), MEMX(&x, N, N, 1, 0, x.ext));        /* half an address */
    SP(MOV, 8, 0, nullptr, MEMX(&x, N, N, 1, 0, x.ext), R(T_RAX));        /* a store into the GOT */
    SP(MOV, 8, 0, nullptr, D(T_RAX), MEMX(&x, N, N, 1, 8, x.ext));        /* the GOT has no displacement */
    SP(MOV, 8, 0, nullptr, D(T_RAX), MEMX(&x, T_RBX, N, 1, 0, x.data));   /* pc-relative takes no base */
    SP(MOV, 8, 0, nullptr, D(T_RAX), MEMX(&x, T_RBX, T_RSP, 1, 0, N));    /* rsp is no index */
    SP(MOV, 8, 0, nullptr, D(T_RAX), MEMX(&x, T_RBX, T_RCX, 3, 0, N));    /* scale 3 */
    SP(MOV, 8, 0, nullptr, MEMX(&x, T_RAX, N, 1, 0, N), MEMX(&x, T_RBX, N, 1, 0, N)); /* two memory operands */
    SP(MOV, 8, 0, nullptr, D(T_RAX), R(T_XMM0 + 1));                      /* not an integer register */
    {
        uint32_t v;
        OK(m_vreg_new(&m, x.f, M_RC_INT, 8, &v));
        SP(MOV, 8, 0, nullptr, D(T_RAX), m_use(v, M_C_REG)); /* a virtual register */
    }
    m_mod_free(&m);
}
#undef N

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: x64_test OUT.s\n");
        return 2;
    }
    const m_target *t = t_x64_target();
    CHECK(t->npregs == T_NPREGS && t->ncc == T_NCC);
    {
        g_arena sa;
        g_arena_init(&sa, 0);
        test_spelled(t, &sa);
        g_arena_free(&sa);
    }
    m_mod m;
    OK(m_mod_init(&m, t));
    ctx c = {&m, nullptr, M_NONE, M_NONE, 0};
    OK(m_mod_sym(&m, "lw_data", 7, M_SK_DATA, &c.data));
    OK(m_mod_sym(&m, "lw_ext", 6, M_SK_EXTERN, &c.ext));
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink text;
    g_memsink_init(&text, &a);
    g_sink *o = &text.sink;
    g_put(o, "\t.text\n");
    unsigned rows = 0;
    for (unsigned op = M_OP_TARGET; op < T_X64_END; op++) {
        const m_instdesc *d = m_desc(t, op);
        CHECK(d != nullptr);
        if (!d) continue;
        rows++;
        char name[64];
        snprintf(name, sizeof name, "row%u_%s", op - M_OP_TARGET, d->name[0] ? d->name : "cxx");
        uint32_t s;
        OK(m_mod_sym(&m, name, strlen(name), M_SK_FUNC, &s));
        OK(m_func_new(&m, s, &c.f));
        long before = c.forms;
        bool reads = d->flagfx == M_FL_READS || d->flagfx == M_FL_READS_WRITES;
        if (d->flags & M_IF_COND) {
            /* a conditional branch stands right before a jump: one block per condition code */
            uint32_t cur = c.f->entry;
            for (unsigned cc = 0; cc < T_NCC; cc++) {
                uint32_t nxt;
                OK(m_block_new(&m, c.f, &nxt));
                uint32_t fl = flags_for(&c, cur);
                m_opnd j[] = {m_blockop(nxt, M_NONE, 0), m_flags_use(fl)};
                OK(m_emit(&m, c.f, cur, op, 0, cc, j, 2, M_NONE, nullptr));
                m_opnd jm[] = {m_blockop(nxt, M_NONE, 0)};
                OK(m_emit(&m, c.f, cur, T_X64_JMP, 0, 0, jm, 1, M_NONE, nullptr));
                c.forms++;
                cur = nxt;
            }
            OK(m_emit(&m, c.f, cur, T_X64_RET, 0, 0, nullptr, 0, M_NONE, nullptr));
        } else if (d->flags & M_IF_TERM) {
            uint32_t target = c.f->entry;
            if (d->flags & M_IF_JUMP) OK(m_block_new(&m, c.f, &target));
            m_opnd ops[8];
            CHECK(!d->nops || fill(&c, d, 8, 0, ops));
            for (unsigned k = 0; k < d->nops; k++)
                if (ops[k].kind == M_OK_BLOCK) ops[k].reg = target;
            OK(m_emit(&m, c.f, c.f->entry, op, 0, 0, ops, d->nops, M_NONE, nullptr));
            c.forms++;
            if (d->flags & M_IF_JUMP) OK(m_emit(&m, c.f, target, T_X64_RET, 0, 0, nullptr, 0, M_NONE, nullptr));
        } else {
            for (unsigned w = 0; w < 6; w++) {
                unsigned width = w == 5 ? 0 : 1u << w;
                if (d->widths ? !(width && (d->widths & (1u << w))) : width != 0) continue;
                unsigned ncc = (d->flags & M_IF_CC) ? T_NCC : 1;
                for (unsigned cc = 0; cc < ncc; cc++)
                    for (unsigned n = 0; n < 64u; n++) {
                        if ((d->flags & M_IF_CC) && n >= 4) break; /* every cc, a few forms */
                        m_opnd ops[9];
                        if (d->nops && !fill(&c, d, width ? width : 8, n, ops)) continue;
                        uint32_t nops = d->nops;
                        if (reads) ops[nops++] = m_flags_use(flags_for(&c, c.f->entry));
                        emit(&c, op, width, cc, ops, nops);
                        if (!d->nops) break;
                    }
            }
            if (op == T_X64_MOV) { /* the address of an extern, through the GOT */
                m_mem x = {M_NONE, M_NONE, 1, 1, 1, 0, 0, c.ext, M_NONE};
                uint32_t mi;
                OK(m_mem_new(&m, c.f, &x, &mi));
                m_opnd ops[] = {m_preg(T_RAX, M_DEF), m_memop(mi)};
                emit(&c, op, 8, 0, ops, 2);
            }
            OK(m_emit(&m, c.f, c.f->entry, T_X64_RET, 0, 0, nullptr, 0, M_NONE, nullptr));
        }
        CHECK(c.forms > before);
        g_memsink diag;
        g_memsink_init(&diag, &a);
        m_vrule first;
        g_err e = m_verify_func(&m, c.f, true, &diag.sink, &first);
        CHECK(e == G_OK);
        if (e != G_OK) fprintf(stderr, "x64_test: row %s does not verify:\n%.*s", name, (int)(diag.len > 2000 ? 2000 : diag.len), diag.data);
        /* the text */
        g_put(o, "\t.globl ");
        g_put(o, name);
        g_put(o, "\n");
        g_put(o, name);
        g_put(o, ":\n");
        uint32_t fidx = m.funcs.len - 1;
        for (uint32_t b = 0; b < c.f->blocks.len; b++) {
            t_label(o, fidx, b);
            g_put(o, ":\n");
            const m_block *bk = m_func_block(c.f, b);
            for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(c.f, i)->next) {
                g_put(o, "\t");
                g_err te = t_x64_inst_text(&m, c.f, fidx, m_func_inst(c.f, i), o);
                CHECK(te == G_OK);
                g_put(o, "\n");
            }
        }
    }
    g_put(o, "\t.data\nlw_data:\n\t.zero 64\n");
    FILE *fp = fopen(argv[1], "wb");
    CHECK(fp && fwrite(text.data, 1, text.len, fp) == text.len);
    if (fp) fclose(fp);
    printf("x64_test: %u rows, %ld forms written to %s\n", rows, c.forms, argv[1]);
    printf("x64_test: %d checks, %d failures\n", checks, failures);
    g_arena_free(&a);
    m_mod_free(&m);
    return failures ? 1 : 0;
}
