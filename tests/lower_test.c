/* lower_test.c - lowered code means what the interpreter says.
 *
 *   lower_test [--gen N] [--gen-mixed N] [--gen-wide N] [--gen-float N] FILE.gir...
 *
 * Lowers each module to x86-64 M-IR, checks every lowered function with the M-IR verifier
 * and for critical edges, and runs it in the simulator (before allocation) on edge-value
 * arguments against g_run: the same results, bit for bit across the whole register (narrow
 * values must come back zero-extended), or the same trap, and the same bytes left in data
 * and in the buffer each pointer argument gets. Each case starts from fresh memory.
 *
 * The modules: one written here with every operation this version lowers at every width,
 * which must be lowered whole with a case compared in each function; with --gen, N generated
 * modules of integers; with --gen-float, of integers and floats; with --gen-mixed, N
 * generated modules of everything; generated modules refused only for the reason this
 * version leaves out on purpose (a tail call that would grow the stack); the files.
 * At the end every row of the operation table is either lowered and run in some compared
 * function, or left out for one of those reasons.
 *
 * A run g_run ends otherwise than by a return or a trap (limits, memory) is counted and
 * skipped. A function whose answers or bytes depend on where the interpreter puts its
 * objects (run at two first addresses) is counted as address-dependent, not compared.
 */
#include "g_gen.h"
#include "g_run.h"
#include "l_asm.h"
#include "l_x64.h"
#include "l_late.h"
#include "l_x64_frame.h"
#include "live_check.h"
#include "m_alloc.h"
#include "m_check.h"
#include "m_live.h"
#include "m_sim.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t lower_flags; /* L_F_ISEL and L_F_LAYOUT with --isel: every check below on that code */
static g_err lower_with(const g_mod *g, m_mod *m, g_arena *a, l_out *out) {
    return l_x64_lower_ex(g, m, nullptr, lower_flags, a, out);
}

static int failures;
static long checks;
#define CHECK(c)                                                                            \
    do {                                                                                    \
        checks++;                                                                           \
        if (!(c)) {                                                                         \
            failures++;                                                                     \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
            if (getenv("LOWEND_FIRST_FAILURE")) exit(1); /* tests/mutants.sh: one is enough */ \
        }                                                                                   \
    } while (0)

static const unsigned argregs[6] = {T_RDI, T_RSI, T_RDX, T_RCX, T_R8, T_R9};
static const unsigned resregs[6] = {T_RAX, T_RDX, T_RCX, T_RSI, T_RDI, T_R8};

typedef struct {
    long funcs, lowered, refused, not_run, cases, compared, addr_dep, skipped, callee_refused, too_deep, late, late_part, live_checked, allocated, alloc_refused, compared_after, breaks_refused, breaks_accepted, framed, laid, locs, long_tails, scanned, compared_scan, in_regs, spilled, moves_spill, moves_scan, scan_breaks_refused, scan_breaks_accepted;
    const char *reasons[64];
    long nreason[64];
    unsigned nreasons;
} tally;
static tally T;

/* Operations met in functions with at least one case compared. */
static bool covered[G_OP_COUNT];

static void cover_region(const g_mod *g, uint32_t rg) {
    const g_regioninfo *ri = g_mod_rgn(g, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE;) {
        const g_nodeinfo *ni = g_mod_node(g, (g_node){n});
        if (ni->op < G_OP_COUNT) covered[ni->op] = true;
        for (uint32_t k = 0; k < ni->nsub; k++) cover_region(g, ni->sub_rgn + k);
        n = ni->next;
    }
}

/* A refusal for a reason this version leaves out on purpose: a tail call that would grow the
 * stack. */
static bool expected_reason(const char *why) { return strcmp(why, L_WHY_TAIL_ROOM) == 0; }

static void count_reason(const char *why) {
    for (unsigned i = 0; i < T.nreasons; i++)
        if (strcmp(T.reasons[i], why) == 0) {
            T.nreason[i]++;
            return;
        }
    if (T.nreasons < 64) {
        T.reasons[T.nreasons] = why;
        T.nreason[T.nreasons++] = 1;
    }
}

/* ---- values to try ------------------------------------------------------------------------- */

static const uint64_t v1[] = {0, 1};
static const uint64_t v8[] = {0, 1, 0x7f, 0x80, 0xff, 0x5a};
static const uint64_t v16[] = {0, 1, 0x7fff, 0x8000, 0xffff, 0x1234};
static const uint64_t v32[] = {0, 1, 0x7fffffff, 0x80000000, 0xffffffff, 0x12345678, 5};
static const uint64_t v64[] = {0, 1, 0x7fffffffffffffff, 0x8000000000000000, ~0ull, 0x123456789abcdef0, 0xffffffff, 3};
/* i128 values, low then high half: 0, 1, -1, MAX, MIN, 2^64, 2^64 - 1, a mixed one, 127 (a
 * count past 64), 64 */
static const uint64_t v128[] = {0, 0, 1, 0, ~0ull, ~0ull, ~0ull, 0x7fffffffffffffff, 0, 0x8000000000000000, 0, 1,
                                ~0ull, 0, 0x123456789abcdef0, 0xfedcba9876543210, 127, 0, 64, 0};

/* floats: zeros, ones, a fraction, the edges of the integer conversions, the largest, the
 * smallest subnormal, infinities, a NaN */
static const uint64_t vf32[] = {0, 0x80000000, 0x3f800000, 0xc0200000, 0x4f000000, 0xcf000000, 0x5f800000,
                                0x7f7fffff, 0x00000001, 0x7f800000, 0xff800000, 0x7fc00000, 0x42ff0000};
static const uint64_t vf64[] = {0, 0x8000000000000000, 0x3ff0000000000000, 0xc004000000000000, 0x41dfffffffc00000,
                                0xc1e0000000200000, 0x43e0000000000000, 0x43f0000000000000, 0x7fefffffffffffff,
                                0x0000000000000001, 0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000000,
                                0x405fe00000000000};

/* The conversions' edges (edge_mode, for the module of conversions): for floats, both sides of
 * every bound fcvt checks at each integer width (MIN, MIN - 1, 2^(N-1), 2^N, -1 and their
 * neighbours), zeros, infinities, a NaN, the smallest subnormal; for integers, values whose
 * conversion to float is a tie or just past one (2^24, 2^53, 2^63 up, 2^64 - 1). */
static bool edge_mode;
static uint64_t ef[2][72];
static unsigned nef[2];
static const uint64_t v32e[] = {0, 1, 0x7fffffff, 0x80000000, 0xffffffff, 0x1000001, 0x1000003, 0x80000080, 0x80000081,
                                0xfeffffff, 0x7fffff80, 0x12345678};
static const uint64_t v64e[] = {0, 1, 0x7fffffffffffffff, 0x8000000000000000, ~0ull, 0x1000001, 0x1000003,
                                0x20000000000001, 0x20000000000003, 0x8000008000000000, 0x8000008000000001,
                                0x8000000000000400, 0x8000000000000401, 0xfffffffffffffc00, 0xffdfffffffffffff,
                                0x7fffffc000000000, 0x7ffffffffffffe00, 0xc000000000000401};
/* i128 pairs, low then high: 0, 1, -1 (2^128 - 1 unsigned: 2^128, an f32's infinity), MAX and
 * MIN, 2^64 - 1 and 2^63 (64 bits, rounding up across 2^64), ties of f64 and f32 at 2^127
 * and at 2^64 broken by a bit of the low half only (or not: to even, both ways), a negative
 * one past 64 bits */
static const uint64_t v128e[] = {0, 0, 1, 0, ~0ull, ~0ull, ~0ull, 0x7fffffffffffffff, 0, 0x8000000000000000,
                                 ~0ull, 0, 0x8000000000000000, 0, 0, 0x8000000000000400, 1, 0x8000000000000400,
                                 0, 0x8000000000000c00, 0, 0x8000008000000000, 1, 0x8000008000000000,
                                 0x800, 1, 0x801, 1, 0x1800, 1, 0x10000000000, 1, 0x10000000001, 1,
                                 0xfffffffffffff800, 0xfffffffffffffffe, 0xfffffffffffff7ff, 0xfffffffffffffffe,
                                 ~0ull, 0x7fffffffffffffff - 1, 0x123456789abcdef0, 0x0fedcba987654321};

static uint64_t fbits(unsigned w, double d) {
    if (w == 4) {
        float f = (float)d;
        uint32_t u;
        memcpy(&u, &f, 4);
        return u;
    }
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static void make_edges(void) {
    for (unsigned k = 0; k < 2; k++) {
        unsigned w = k ? 8 : 4, n = 0;
        uint64_t *e = ef[k];
        uint64_t inf = w == 4 ? 0x7f800000 : 0x7ff0000000000000ull, sign = w == 4 ? 0x80000000 : 1ull << 63;
        e[n++] = 0, e[n++] = sign, e[n++] = inf, e[n++] = inf | sign, e[n++] = w == 4 ? 0x7fc00000 : 0x7ff8000000000000ull;
        e[n++] = 1, e[n++] = fbits(w, 0.5), e[n++] = fbits(w, -0.5), e[n++] = fbits(w, -1.0), e[n++] = fbits(w, -1.0) - 1;
        static const unsigned widths[] = {1, 8, 16, 32, 64, 128};
        for (unsigned i = 0; i < 6; i++) {
            double h = 1;
            for (unsigned b = 1; b < widths[i]; b++) h *= 2; /* 2^(N-1) */
            uint64_t m = fbits(w, -h), m1 = fbits(w, -h - 1);
            e[n++] = m, e[n++] = m - 1, e[n++] = m + 1;    /* MIN, toward 0, away */
            e[n++] = m1, e[n++] = m1 - 1;                  /* MIN - 1 (or its nearest), toward 0 */
            e[n++] = fbits(w, h), e[n++] = fbits(w, h) - 1; /* 2^(N-1), below */
            e[n++] = fbits(w, 2 * h), e[n++] = fbits(w, 2 * h) - 1;
        }
        nef[k] = n;
    }
}

/* Values of 16 bytes for lanes of type t, as pairs. L is a list of m values of the element
 * (every byte; for the wider ones the edges): the first argument of a function takes them in
 * order, N lanes at a time, any later one takes m vectors, each a lane further on, so that
 * the first two together put every pair of L in some lane. */
#define LANE_CASES 4096
static uint64_t lane_tab[G_TY_COUNT][2][2 * 256];
static const uint64_t *lane_vals(g_ty t, uint32_t pos, unsigned *n) {
    static const uint64_t ints[16] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff,
                                      0x7fffffffffffffff, 0x8000000000000000, ~0ull, 0x9e3779b97f4a7c15};
    static const uint64_t words[16] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x100, 0x7ffe, 0x7fff, 0x8000, 0x8001, 0xff80, 0xffff, 0xfffe, 0x1234, 0xa5c3};
    static const uint64_t dbl[16] = {0, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000, 0x7ff0000000000000, 0xfff0000000000000,
                                     0x7ff8000000000000, 1, 0x3fd5555555555555, 0x7fefffffffffffff, 0x4008000000000000, 0xc008000000000000,
                                     0x0010000000000000, 0x4340000000000001, 0x3fe0000000000000, 0xffefffffffffffff};
    static const uint64_t flt[16] = {0, 0x80000000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000, 0x7fc00000, 1,
                                     0x3eaaaaab, 0x7f7fffff, 0x40400000, 0xc0400000, 0x00800000, 0x4b800001, 0x3f000000, 0xff7fffff};
    g_ty e = g_ty_elem(t);
    const uint64_t *L = e == G_TY_I16 ? words : e == G_TY_F32 ? flt : e == G_TY_F64 ? dbl : ints;
    unsigned N = g_ty_lanes(t), w = 128 / N, m = e == G_TY_I8 ? 256 : 16;
    uint64_t *tab = lane_tab[t][pos ? 1 : 0], mask = w == 64 ? ~0ull : (1ull << w) - 1;
    *n = pos ? m : m / N;
    memset(tab, 0, sizeof lane_tab[t][0]);
    for (unsigned i = 0; i < *n; i++)
        for (unsigned k = 0; k < N; k++) {
            unsigned q = (pos ? i + k : N * i + k) % m;
            tab[2 * i + k * w / 64] |= ((e == G_TY_I8 ? q : L[q]) & mask) << (k * w % 64);
        }
    return tab;
}

static bool in_xmm(g_ty t) { return g_ty_is_float(t) || g_ty_is_lane(t); }
/* Whether a value takes both words of a g_word. */
static bool two_words(g_ty t) { return t == G_TY_I128 || g_ty_is_lane(t); }

static const uint64_t *vals_of(g_ty t, uint32_t pos, unsigned *n) {
    if (g_ty_is_lane(t)) return lane_vals(t, pos, n);
    if (edge_mode) switch (t) {
        case G_TY_F32: *n = nef[0]; return ef[0];
        case G_TY_F64: *n = nef[1]; return ef[1];
        case G_TY_I32: *n = sizeof v32e / sizeof v32e[0]; return v32e;
        case G_TY_I64: *n = sizeof v64e / sizeof v64e[0]; return v64e;
        case G_TY_I128: *n = sizeof v128e / sizeof v128e[0] / 2; return v128e; /* pairs */
        default: break;
        }
    switch (t) {
    case G_TY_F32: *n = sizeof vf32 / sizeof vf32[0]; return vf32;
    case G_TY_F64: *n = sizeof vf64 / sizeof vf64[0]; return vf64;
    case G_TY_I1: *n = 2; return v1;
    case G_TY_I8: *n = 6; return v8;
    case G_TY_I16: *n = 6; return v16;
    case G_TY_I32: *n = 7; return v32;
    case G_TY_I64: *n = 8; return v64;
    case G_TY_I128: *n = sizeof v128 / sizeof v128[0] / 2; return v128; /* pairs */
    default: *n = 0; return nullptr;
    }
}

/* ---- the simulator side --------------------------------------------------------------------- */

/* The simulator's memory: objects of its own, at addresses of its own, each live or not. */
typedef struct {
    uint64_t addr, size;
    unsigned char *bytes;
    unsigned char *def; /* by byte: which of its bits are defined (an 8-byte move may carry undefined ones) */
    bool live;
} mobj;
typedef struct {
    mobj *o;
    unsigned n, cap;
    uint64_t next;
    unsigned last; /* the object found last: looked at first */
} smem;

#define SIM_FIRST (1ull << 44)

static uint64_t smem_new(smem *mm, uint64_t size, uint64_t align, int fill) {
    if (size == 0) size = 1;
    if (align == 0) align = 1;
    uint64_t a = (mm->next + align - 1) & ~(align - 1);
    mm->next = a + size + 64; /* a gap, so a step past one object meets none */
    if (mm->n == mm->cap) {
        mm->cap = mm->cap * 2 + 16;
        mm->o = realloc(mm->o, mm->cap * sizeof *mm->o);
        if (!mm->o) abort();
    }
    unsigned char *b = malloc(size), *d = malloc(size);
    if (!b || !d) abort();
    memset(b, fill, size);
    memset(d, 0xff, size);
    mm->o[mm->n++] = (mobj){a, size, b, d, true};
    return a;
}

static bool smem_in(const mobj *o, uint64_t a, uint64_t n) {
    return o->live && a >= o->addr && n <= o->size && a - o->addr <= o->size - n;
}

static mobj *smem_find(smem *mm, uint64_t a, uint64_t n) {
    if (mm->last < mm->n && smem_in(&mm->o[mm->last], a, n)) return &mm->o[mm->last];
    for (unsigned k = mm->n; k-- > 0;)
        if (smem_in(&mm->o[k], a, n)) {
            mm->last = k;
            return &mm->o[k];
        }
    return nullptr;
}

/* A dead object is never found again: drop it, so the list stays short. */
static void smem_drop(smem *mm, uint64_t a) {
    for (unsigned k = mm->n; k-- > 0;)
        if (mm->o[k].addr == a) {
            free(mm->o[k].bytes);
            free(mm->o[k].def);
            mm->o[k] = mm->o[--mm->n];
            mm->last = 0;
            return;
        }
}

static void smem_free(smem *mm) {
    for (unsigned k = 0; k < mm->n; k++) {
        free(mm->o[k].bytes);
        free(mm->o[k].def);
    }
    free(mm->o);
    *mm = (smem){0};
}

/* A trap routine called with an address that is no trap record's. */
#define NO_RECORD (~0ull)

typedef struct {
    const g_mod *g;
    m_mod *m;
    l_out *lo;
    uint32_t trap_sym, memcpy_sym, memset_sym;
    uint64_t *symaddr; /* by M-IR symbol */
    smem *mm;
    unsigned depth;
    bool callee_refused, too_deep;
    bool dirty_externs; /* an extern returns rax 0xdeadbeefcafe0012 and rdx 0xffffffff00000034 */
    m_func **funcs;     /* by symbol: the functions calls run (nullptr: lo->funcs, before allocation) */
    bool framed;        /* the functions have frames: slots are on the stack, calls push and check */
    const char *frame_why; /* why a frame check failed */
    uint64_t tails;     /* tail jumps run */
} sim;

/* ---- the stack (functions with frames) ------------------------------------------------------- */

/* One stack for every case: its bytes start undefined, and after a case only the part it
 * touched is made undefined again. An access more than a page below the lowest one so far
 * steps over a guard page, which a real stack would fault on; the bottom is "too deep". */
#define STK_SIZE (8u << 20)
#define STK_TOP (1ull << 46)
#define STK_BASE (STK_TOP - STK_SIZE)
#define RET_MARK 0x7e7e7e7e00000000ull /* a return address, plus the depth */
static unsigned char *stk_bytes, *stk_def;
static uint64_t stk_low = STK_TOP;

static void stk_reset(void) {
    if (!stk_bytes) {
        stk_bytes = calloc(STK_SIZE, 1);
        stk_def = calloc(STK_SIZE, 1);
        if (!stk_bytes || !stk_def) abort();
    }
    if (stk_low < STK_TOP) memset(stk_def + (stk_low - STK_BASE), 0, STK_TOP - stk_low);
    stk_low = STK_TOP;
}

/* The bytes and defined masks at [a, a+n), on the stack or in an object; nullptr if none. */
static unsigned char *mem_at(sim *h, uint64_t a, uint64_t n, unsigned char **def) {
    if (a >= STK_BASE - (1ull << 30) && a < STK_TOP) {
        if (n > STK_TOP - a) return nullptr;
        if (a < STK_BASE) {
            h->too_deep = true;
            return nullptr;
        }
        if (a + 4096 < stk_low) {
            h->frame_why = "the stack was touched more than a page below its lowest touch so far (a guard page stepped over)";
            return nullptr;
        }
        if (a < stk_low) stk_low = a;
        *def = stk_def + (a - STK_BASE);
        return stk_bytes + (a - STK_BASE);
    }
    mobj *o = smem_find(h->mm, a, n);
    if (!o) return nullptr;
    *def = o->def + (a - o->addr);
    return o->bytes + (a - o->addr);
}

/* One running function: its slots get objects the first time they are used, filled with
 * 0xa5, so code that leaves out a slot's zero fill reads something else. */
typedef struct {
    sim *h;
    const m_func *f;
    uint64_t *slots;
    uint64_t in_base; /* before frames: where the arguments past the registers are (the caller's area) */
} frame;

static bool sim_load_d(void *ctx, uint64_t a, unsigned n, uint64_t *out, uint64_t *def) {
    unsigned char *dp, *b = mem_at(((frame *)ctx)->h, a, n, &dp);
    if (!b) return false;
    uint64_t v = 0, d = 0;
    for (unsigned k = 0; k < n; k++) {
        v |= (uint64_t)b[k] << (8 * k);
        d |= (uint64_t)dp[k] << (8 * k);
    }
    *out = v;
    *def = n == 8 ? d : d | ~((1ull << (8 * n)) - 1);
    return true;
}

static bool sim_store_d(void *ctx, uint64_t a, unsigned n, uint64_t v, uint64_t d) {
    unsigned char *dp, *b = mem_at(((frame *)ctx)->h, a, n, &dp);
    if (!b) return false;
    for (unsigned k = 0; k < n; k++) {
        b[k] = (unsigned char)(v >> (8 * k));
        dp[k] = (unsigned char)(d >> (8 * k));
    }
    return true;
}

/* Without masks: a load of undefined bytes is refused, a store makes them defined. */
static bool sim_load(void *ctx, uint64_t a, unsigned n, uint64_t *out) {
    uint64_t d = 0;
    return sim_load_d(ctx, a, n, out, &d) && d == ~0ull;
}

static bool sim_store(void *ctx, uint64_t a, unsigned n, uint64_t v) { return sim_store_d(ctx, a, n, v, ~0ull); }

static uint64_t sim_symaddr(void *ctx, uint32_t sym) { return ((frame *)ctx)->h->symaddr[sym]; }

static uint64_t sim_slotaddr(void *ctx, uint32_t k) {
    frame *fr = ctx;
    if (m_func_slot(fr->f, k)->kind == M_SLOT_ARGS_IN) return fr->in_base; /* the caller's: not this frame's to drop */
    if (!fr->slots[k]) {
        const m_slot *sl = m_func_slot(fr->f, k);
        fr->slots[k] = smem_new(fr->h->mm, sl->size, sl->align, 0xa5);
    }
    return fr->slots[k];
}

static m_simstop run_func(sim *h, const m_func *f, m_simval *p, uint64_t *steps, uint64_t in_base);

/* memcpy and memset, as the C library has them */
static m_simstop c_routine(sim *h, const m_simval *regs, bool cpy) {
    if (regs[T_RDI].d != ~0ull || regs[T_RSI].d != ~0ull || regs[T_RDX].d != ~0ull) return M_SIM_UNDEF;
    uint64_t dst = regs[T_RDI].v, src = regs[T_RSI].v, n = regs[T_RDX].v;
    if (n == 0) return M_SIM_NEXT;
    unsigned char *dd = nullptr, *sd = nullptr;
    unsigned char *sr = cpy ? mem_at(h, src, n, &sd) : nullptr; /* a stack source is touched first, from its low end */
    unsigned char *d = (!cpy || sr) ? mem_at(h, dst, n, &dd) : nullptr;
    if (!d || (cpy && !sr)) return M_SIM_MEMORY;
    if (cpy) {
        memmove(d, sr, n);
        memmove(dd, sd, n); /* undefined bytes stay undefined */
    } else {
        memset(d, (int)(src & 0xff), n);
        memset(dd, 0xff, n);
    }
    return M_SIM_NEXT;
}

#define X64_KEEPS (1ull << T_RBX | L_X64_PN_FREE)
static const unsigned callee_saved[] = {T_RBX, T_RBP, T_R12, T_R13, T_R14, T_R15};
#define NCS (sizeof callee_saved / sizeof callee_saved[0])

/* A frame check, on the way back from a function entered with rsp = sp: rsp is back, the
 * return address is untouched, and the callee-saved registers hold what they held
 * (skipping r12..r15 for internal preserve_none callees). */
static bool came_back_ex(sim *h, const m_simval *now, const m_simval *before, uint64_t sp, bool preserve_none) {
    unsigned char *d;
    unsigned char *b = mem_at(h, sp, 8, &d);
    uint64_t mark = 0;
    for (unsigned k = 0; b && k < 8; k++) mark |= (uint64_t)b[k] << (8 * k);
    if (now[T_RSP].v != sp || now[T_RSP].d != ~0ull) h->frame_why = "rsp is not where it was when the function was entered";
    else if (!b || mark != RET_MARK + h->depth) h->frame_why = "the return address was overwritten";
    unsigned ncs = preserve_none ? 2 : NCS;
    for (unsigned k = 0; k < ncs && !h->frame_why; k++)
        if (now[callee_saved[k]].v != before[callee_saved[k]].v || now[callee_saved[k]].d != before[callee_saved[k]].d)
            h->frame_why = "a callee-saved register does not hold what it held when the function was entered";
    return h->frame_why == nullptr;
}

static bool came_back(sim *h, const m_simval *now, const m_simval *before, uint64_t sp) {
    return came_back_ex(h, now, before, sp, false);
}

static bool sim_is_pn(const sim *h, uint32_t sym) {
    return h->lo && h->lo->pn && sym < h->g->syms.len && h->lo->pn[sym];
}

static void (*SV_hook)(sim *h, const char *name, const m_simval *regs, uint64_t stk_base);

/* A return address at sp, defined. */
/* What an extern expects of its arguments, as C types written here by hand (not read from the
 * extension words, so that a wrong reading of them cannot agree with itself): the extern named
 * XC.name checks, when called, that each argument register holds want[k] as its C type has
 * it - a signed char or short sign-extended to 32 bits, an unsigned one or a _Bool
 * zero-extended, a long whole - with those bits defined. */
typedef enum { C_LONG, C_SCHAR, C_UCHAR, C_SSHORT, C_USHORT, C_BOOL, C_UINT, C_DOUBLE, C_FLOAT } ctype;
static struct {
    const char *name;
    unsigned n;
    ctype ct[8];
    uint64_t want[8];
    unsigned calls, bad;
} XC;

static void ext_args_check(const m_simval *regs) {
    XC.calls++;
    unsigned ni = 0, nf = 0; /* integers in rdi ..., floats in xmm0 ... */
    for (unsigned k = 0; k < XC.n; k++) {
        bool fl = XC.ct[k] == C_DOUBLE || XC.ct[k] == C_FLOAT;
        m_simval r = fl ? regs[T_XMM0 + nf++] : regs[argregs[ni++]];
        uint64_t w = XC.want[k], mask = 0xffffffffull, want;
        switch (XC.ct[k]) {
        case C_LONG:
        case C_DOUBLE: mask = ~0ull, want = w; break;
        case C_UINT:
        case C_FLOAT: want = w & mask; break;
        case C_SCHAR: want = (uint32_t)(int32_t)(int8_t)(uint8_t)w; break;
        case C_UCHAR: want = (uint8_t)w; break;
        case C_SSHORT: want = (uint32_t)(int32_t)(int16_t)(uint16_t)w; break;
        case C_USHORT: want = (uint16_t)w; break;
        default: want = w & 1; break;
        }
        if ((r.d & mask) != mask || (r.v & mask) != want) {
            XC.bad++;
            fprintf(stderr, "lower_test: @%s argument %u: wants 0x%llx (C type %d), the register holds 0x%llx (defined 0x%llx)\n",
                    XC.name, k, (unsigned long long)want, (int)XC.ct[k], (unsigned long long)(r.v & mask),
                    (unsigned long long)(r.d & mask));
        }
    }
}

static bool put_mark(sim *h, uint64_t sp, uint64_t mark) {
    unsigned char *d = nullptr, *b = mem_at(h, sp, 8, &d);
    if (!b || !d) return false;
    for (unsigned k = 0; k < 8; k++) {
        b[k] = (unsigned char)(mark >> (8 * k));
        d[k] = 0xff;
    }
    return true;
}

/* A call, as the CPU makes it: rsp 16-aligned before it, then the return address pushed. */
static bool push_return(sim *h, const m_simval *regs, uint64_t *sp) {
    if (regs[T_RSP].d != ~0ull || regs[T_RSP].v % 16 != 0) {
        h->frame_why = "a call with rsp not 16-aligned";
        return false;
    }
    *sp = regs[T_RSP].v - 8;
    return put_mark(h, *sp, RET_MARK + h->depth + 1);
}

static m_simstop on_call(void *ctx, m_simstate *s, const m_simval *regs, uint32_t sym, uint64_t addr) {
    sim *h = ((frame *)ctx)->h;
    uint64_t sp = 0;
    if (h->framed && !push_return(h, regs, &sp)) return M_SIM_MEMORY;
    if (sym == M_NONE) { /* call *r: the function at that address */
        for (uint32_t k = 0; k < h->g->syms.len; k++) {
            const g_syminfo *si = g_mod_sym(h->g, (g_sym){k});
            if (h->symaddr[k] == addr && (si->kind == G_SK_FUNC || (h->dirty_externs && si->kind == G_SK_EXTERN))) {
                sym = k;
                break;
            }
        }
        if (sym == M_NONE) return M_SIM_MEMORY;
    }
    if (sym == h->trap_sym) { /* rdi: the address of a trap record; the record's symbol travels up */
        if (regs[T_RDI].d != ~0ull) return M_SIM_UNDEF;
        s->addr = NO_RECORD;
        for (uint32_t k = h->g->syms.len; k < h->m->syms.len; k++) {
            const m_sym *ms = g_vec_at(&h->m->syms, k);
            if (h->symaddr[k] == regs[T_RDI].v && ms->kind == M_SK_DATA && ms->local) s->addr = k;
        }
        return M_SIM_TRAP;
    }
    if (sym == h->memcpy_sym || sym == h->memset_sym) return c_routine(h, regs, sym == h->memcpy_sym);
    if (h->dirty_externs && sym < h->g->syms.len && g_mod_sym(h->g, (g_sym){sym})->kind == G_SK_EXTERN) {
        frame *caller = ctx;
        uint64_t stk_base = h->framed ? regs[T_RSP].v : 0;
        if (!h->framed)
            for (uint32_t k = 0; k < caller->f->slots.len; k++)
                if (m_func_slot(caller->f, k)->kind == M_SLOT_ARGS_OUT) stk_base = sim_slotaddr(ctx, k);
        if (XC.name && strcmp(g_mod_sym(h->g, (g_sym){sym})->name, XC.name) == 0) ext_args_check(regs);
        if (SV_hook) SV_hook(h, g_mod_sym(h->g, (g_sym){sym})->name, regs, stk_base);
        s->p[T_RAX] = (m_simval){0xdeadbeefcafe0012ull, ~0ull, 0, 0}; /* SysV leaves the bits above a result open */
        s->p[T_RDX] = (m_simval){0xffffffff00000034ull, ~0ull, 0, 0};
        s->p[T_XMM0] = (m_simval){0x400921fb54442d18ull, ~0ull, 0, 0}; /* pi; as an f32, its low half */
        s->p[T_XMM0 + 1] = (m_simval){0x5a5a5a5a3fc00000ull, ~0ull, 0, 0}; /* 1.5 as an f32, dirt above it */
        return M_SIM_NEXT;
    }
    m_func **fs = h->funcs ? h->funcs : h->lo->funcs;
    if (sym >= h->g->syms.len || !fs[sym]) {
        h->callee_refused = true;
        return M_SIM_UNSUPPORTED;
    }
    if (h->depth >= 1000) { /* a tail call is a call until frames exist */
        h->too_deep = true;
        return M_SIM_LIMIT;
    }
    m_simval p[T_NPREGS];
    memcpy(p, regs, sizeof p);
    if (h->framed) p[T_RSP].v = sp;
    uint64_t steps = 0;
    h->depth++;
    uint64_t in_base = 0; /* before frames: the caller's outgoing area is the callee's incoming one */
    if (!h->framed) {
        frame *caller = ctx;
        for (uint32_t k = 0; k < caller->f->slots.len; k++)
            if (m_func_slot(caller->f, k)->kind == M_SLOT_ARGS_OUT) in_base = sim_slotaddr(ctx, k);
    }
    m_simstop st = run_func(h, fs[sym], p, &steps, in_base);
    if (st == M_SIM_RET && h->framed && !came_back_ex(h, p, regs, sp, sim_is_pn(h, sym))) st = M_SIM_MEMORY;
    h->depth--;
    if (st != M_SIM_RET) {
        s->addr = p[T_RDI].v; /* a trap's code travels up */
        return st;
    }
    /* Real hardware leaves whatever a preserve_none callee wrote in r12..r15. */
    if (sim_is_pn(h, sym))
        for (unsigned r = T_R12; r <= T_R15; r++) s->p[r] = p[r];
    /* only the callee's results come back defined; the call left the rest of the clobbered
     * registers undefined, so a caller reading one result too many stops */
    const g_syminfo *csi = g_mod_sym(h->g, (g_sym){sym});
    if (g_sym_is_cabi(csi) && csi->pabi && csi->pabi[0].kind == G_PABI_SRET) {
        s->p[T_RAX] = p[T_RAX];
        s->p[T_RDX] = p[T_RDX];
        s->p[T_XMM0] = p[T_XMM0];
        s->p[T_XMM0 + 1] = p[T_XMM0 + 1];
        return M_SIM_NEXT;
    }
    const g_ftypeinfo *ft = g_mod_ftypeinfo(h->g, (g_ftype){csi->ftype});
    unsigned nr = 0, nfr = 0;
    for (uint32_t k = 0; k < ft->nres; k++) {
        g_ty rt = g_mod_ftype_result(h->g, ft, k);
        if (rt == G_TY_ST) continue;
        if (in_xmm(rt) && nfr < 4) {
            s->p[T_XMM0 + nfr] = p[T_XMM0 + nfr];
            nfr++;
        } else if (!in_xmm(rt)) { /* an i128 in two registers or none (then in memory) */
            unsigned nh = rt == G_TY_I128 ? 2 : 1;
            if (nr + nh <= 6)
                for (unsigned h2 = 0; h2 < nh; h2++, nr++) s->p[resregs[nr]] = p[resregs[nr]];
        }
    }
    return M_SIM_NEXT;
}

static m_simstop run_func(sim *h, const m_func *f, m_simval *p, uint64_t *steps, uint64_t in_base) {
    m_simval entry[T_NPREGS]; /* as the function was entered: a tail jump must leave rsp and the callee-saved so */
    memcpy(entry, p, sizeof entry);
    for (;;) { /* a tail jump runs its callee in place of the function, in this loop: no depth */
        m_simval *v = calloc(f->vregs.len + 1, sizeof *v);
        uint64_t *slots = calloc(f->slots.len + 1, sizeof *slots);
        if (!v || !slots) abort();
        frame fr = {h, f, slots, in_base};
        m_simstate s = {.m = h->m, .f = f, .v = v, .ctx = &fr, .call = on_call, .load = sim_load, .store = sim_store,
                        .load_d = sim_load_d, .store_d = sim_store_d, .symaddr = sim_symaddr,
                        .slotaddr = h->framed ? nullptr : sim_slotaddr}; /* with frames, a slot left unplaced stops */
        memcpy(s.p, p, sizeof s.p);
        m_simstop st = *steps > 50000000 ? M_SIM_LIMIT : m_sim_run(&s, 50000000);
        memcpy(p, s.p, sizeof s.p);
        if (st == M_SIM_TRAP) p[T_RDI] = (m_simval){s.addr, ~0ull, 0, 0};
        if (st != M_SIM_RET && st != M_SIM_TRAP && st != M_SIM_LIMIT && st != M_SIM_TAIL && !h->callee_refused && !h->too_deep)
            fprintf(stderr, "lower_test:   the simulator stopped (%d) at b%u.%u: %s\n", (int)st, s.at_block, s.at_inst,
                    s.why ? s.why : "?");
        for (uint32_t k = 0; k < f->slots.len; k++) /* a function's slots die when it returns or tail-calls */
            if (slots[k]) smem_drop(h->mm, slots[k]);
        *steps += s.steps;
        free(slots);
        free(v);
        if (st != M_SIM_TAIL) return st;
        h->tails++;
        /* with frames: the frame is gone, the return address and the caller's registers as they came */
        if (h->framed && !came_back_ex(h, p, entry, entry[T_RSP].v, sim_is_pn(h, f->sym))) return M_SIM_MEMORY;
        m_func **fs = h->funcs ? h->funcs : h->lo->funcs;
        if (s.target >= h->g->syms.len || !fs[s.target]) {
            h->callee_refused = true;
            return M_SIM_UNSUPPORTED;
        }
        f = fs[s.target];
    }
}

/* ---- the shape of the flattened code ------------------------------------------------------------- */

/* A cold block that needs nothing on its way in: no parameters, and every register it reads
 * (virtual, before allocation) written in it before. */
static bool self_contained_cold(const m_func *f, uint32_t b) {
    const m_block *bl = m_func_block(f, b);
    if (!bl->cold || bl->nparams) return false;
    bool *def = calloc(f->vregs.len + 1, sizeof *def);
    if (!def) abort();
    bool ok = true;
    for (uint32_t i = bl->first; i != M_NONE && ok; i = m_func_inst(f, i)->next) {
        const m_inst *in = m_func_inst(f, i);
        for (uint32_t k = 0; k < in->nops && ok; k++) { /* the uses first: an instruction reads before it writes */
            const m_opnd *o = m_func_opnd(f, in->ops + k);
            if ((o->kind == M_OK_REG || o->kind == M_OK_FLAGS) && o->role == M_USE && !o->phys) ok = o->reg < f->vregs.len && def[o->reg];
            if (o->kind == M_OK_MEM) {
                const m_mem *mm = m_func_mem(f, o->reg);
                if (mm->base != M_NONE && !mm->base_phys) ok &= mm->base < f->vregs.len && def[mm->base];
                if (mm->index != M_NONE && !mm->index_phys) ok &= mm->index < f->vregs.len && def[mm->index];
            }
        }
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(f, in->ops + k);
            if ((o->kind == M_OK_REG || o->kind == M_OK_FLAGS) && o->role == M_DEF && !o->phys && o->reg < f->vregs.len) def[o->reg] = true;
        }
    }
    free(def);
    return ok;
}

/* No critical edge: a block that may go to two places goes only to blocks with one way in,
 * but for a cold block that needs nothing on its way in (a trap's, shared). The lowering
 * promises it so that moves on an edge always have a block to go in. */
static bool no_critical_edges(const m_func *f, const char **why) {
    uint32_t nb = f->blocks.len;
    uint32_t *npred = calloc(nb + 1, sizeof *npred), *nsucc = calloc(nb + 1, sizeof *nsucc);
    if (!npred || !nsucc) abort();
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t b = 0; b < nb; b++) {
            const m_block *bl = m_func_block(f, b);
            for (uint32_t i = bl->first; i != M_NONE; i = m_func_inst(f, i)->next) {
                const m_inst *in = m_func_inst(f, i);
                for (uint32_t k = 0; k < in->nops; k++) {
                    const m_opnd *o = m_func_opnd(f, in->ops + k);
                    if (o->kind != M_OK_BLOCK) continue;
                    if (pass == 0) {
                        npred[o->reg]++;
                        nsucc[b]++;
                    } else if (nsucc[b] > 1 && npred[o->reg] > 1 && !self_contained_cold(f, o->reg)) {
                        *why = "a block with two ways out goes to a block with two ways in";
                        free(npred);
                        free(nsucc);
                        return false;
                    }
                }
            }
        }
    free(npred);
    free(nsucc);
    return true;
}

/* The check itself: b0 goes to b1 or b2, and b1 goes to b2 too, so b0 -> b2 is critical. */
static void test_critical_check(void) {
    /* k = 0: b2 an ordinary block, refused; 1: b2 cold and needing nothing on its way in (a
     * shared trap block), taken; 2: b2 cold but reading a register from before, refused */
    for (int k = 0; k < 3; k++) {
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        uint32_t s = 0, b1 = 0, b2 = 0, a = 0, fl = 0, c = 0;
        m_func *f = nullptr;
        CHECK(m_mod_sym(&m, "f", 1, M_SK_FUNC, &s) == G_OK);
        CHECK(m_func_new(&m, s, &f) == G_OK);
        CHECK(m_block_new(&m, f, &b1) == G_OK && m_block_new(&m, f, &b2) == G_OK);
        CHECK(m_vreg_new(&m, f, M_RC_INT, 8, &a) == G_OK && m_vreg_new(&m, f, M_RC_FLAGS, 0, &fl) == G_OK &&
              m_vreg_new(&m, f, M_RC_INT, 8, &c) == G_OK);
        CHECK(m_emit(&m, f, f->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_fixed(m_def(a, M_C_ANY), T_RDI)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_TEST, 8, 0, (const m_opnd[]){m_use(a, M_C_REG), m_use(a, M_C_REG), m_flags_def(fl)}, 3, M_NONE,
                     nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_JCC, 0, T_CC_NE, (const m_opnd[]){m_blockop(b1, M_NONE, 0), m_flags_use(fl)}, 2, M_NONE,
                     nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_JMP, 0, 0, (const m_opnd[]){m_blockop(b2, M_NONE, 0)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, b1, T_X64_JMP, 0, 0, (const m_opnd[]){m_blockop(b2, M_NONE, 0)}, 1, M_NONE, nullptr) == G_OK);
        if (k == 2)
            CHECK(m_emit(&m, f, b2, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(c, M_C_REG), m_use(a, M_C_REG)}, 2, M_NONE, nullptr) == G_OK);
        else
            CHECK(m_emit(&m, f, b2, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(c, M_C_REG), m_imm(1)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, b2, T_X64_RET, 0, 0, nullptr, 0, M_NONE, nullptr) == G_OK);
        m_func_block(f, b2)->cold = k > 0;
        CHECK(m_verify_func(&m, f, false, nullptr, nullptr) == G_OK); /* M-IR itself allows it */
        const char *why = nullptr;
        bool none = no_critical_edges(f, &why);
        CHECK(k == 1 ? none : !none && why != nullptr);
        m_mod_free(&m);
    }
}

/* Runs lowered function fn (and, when framed, allocated with the callee-saved registers first
 * and framed) with integer arguments in, externs answering dirty; *rax gets rax, *stop (if
 * not null) how it stopped and *rdi (if not null) rdi, which after a trap names its record.
 * True when it returned whole. */
static m_simval last_regs[T_NPREGS]; /* every register as the last sim_ints run left it */
static const ctype *arg_kinds;       /* sim_ints: the C types of its arguments, or null for integers */

static bool sim_ints(const g_mod *g, m_mod *m, l_out *lo, g_arena *a, m_func *fn, const uint64_t *in, unsigned nin, bool framed,
                     m_simval *rax, m_simstop *stop, m_simval *rdi) {
    uint64_t *symaddr = calloc(m->syms.len + 1, sizeof *symaddr);
    m_func **fs = calloc(g->syms.len + 1, sizeof *fs);
    if (!symaddr || !fs) abort();
    m_func *run = fn;
    if (framed) {
        for (uint32_t k = 0; k < g->syms.len; k++) {
            if (!lo->funcs[k]) continue;
            m_alloc_out ao;
            l_frame_out fo;
            if (m_alloc_spill(m, lo->funcs[k], M_ALLOC_CALLEE_SAVED_FIRST, a, &ao) != G_OK || ao.refused || !ao.f2) {
                free(symaddr);
                free(fs);
                return false;
            }
            if (l_x64_frame(m, ao.f2, a, &fo) != G_OK || fo.refused || !fo.f3) {
                free(symaddr);
                free(fs);
                return false;
            }
            if (m_verify_func(m, fo.f3, true, nullptr, nullptr) != G_OK) {
                free(symaddr);
                free(fs);
                return false;
            }
            fs[k] = fo.f3;
            if (lo->funcs[k] == fn) run = fo.f3;
        }
    } else if (m_verify_func(m, fn, false, nullptr, nullptr) != G_OK) {
        free(symaddr);
        free(fs);
        return false;
    }
    smem mm = {.next = SIM_FIRST};
    for (uint32_t k = 0; k < m->syms.len; k++) { /* data in memory, the rest apart (no bytes to touch) */
        const g_syminfo *ki = k < g->syms.len ? g_mod_sym(g, (g_sym){k}) : nullptr;
        if (ki && ki->kind == G_SK_DATA) {
            symaddr[k] = smem_new(&mm, ki->nbytes, ki->align, 0);
            if (ki->nbytes) memcpy(smem_find(&mm, symaddr[k], 1)->bytes, ki->bytes, ki->nbytes);
        } else {
            symaddr[k] = (1ull << 45) + 16ull * k;
        }
    }
    sim h = {g, m, lo, g->syms.len, g->syms.len + 1, g->syms.len + 2, symaddr, &mm, 0, false, false, true,
             framed ? fs : nullptr, framed, nullptr, 0};
    stk_reset();
    uint64_t sp0 = STK_TOP - 8;
    m_simval p[T_NPREGS] = {0}, entry[T_NPREGS];
    p[T_RSP] = (m_simval){framed ? sp0 : 0x7ff0000, ~0ull, 0, 0};
    if (framed && !put_mark(&h, sp0, RET_MARK)) return false;
    for (unsigned k = 0, ni = 0, nf = 0; k < nin; k++) {
        bool fl = arg_kinds && (arg_kinds[k] == C_DOUBLE || arg_kinds[k] == C_FLOAT);
        p[fl ? T_XMM0 + nf++ : argregs[ni++]] = (m_simval){in[k], fl && arg_kinds[k] == C_FLOAT ? 0xffffffffull : ~0ull, 0, 0};
    }
    for (unsigned k = 0; framed && k < NCS; k++) p[callee_saved[k]] = (m_simval){0x0c5e000000000000ull + k, ~0ull, 0, 0};
    memcpy(entry, p, sizeof entry);
    uint64_t steps = 0;
    m_simstop st = run_func(&h, run, p, &steps, 0);
    bool ok = st == M_SIM_RET && (!framed || came_back(&h, p, entry, sp0));
    if (stop) *stop = st;
    if (rdi) *rdi = p[T_RDI];
    if (h.frame_why) fprintf(stderr, "lower_test: extern call, framed: %s\n", h.frame_why);
    *rax = p[T_RAX];
    memcpy(last_regs, p, sizeof last_regs);
    smem_free(&mm);
    free(symaddr);
    free(fs);
    return ok;
}

/* Runs lowered function fn (and, when framed, allocated with the callee-saved registers first
 * and framed) with integer arguments in, externs answering dirty; *rax gets rax. */
static bool sim_ints(const g_mod *g, m_mod *m, l_out *lo, g_arena *a, m_func *fn, const uint64_t *in, unsigned nin, bool framed,
                     m_simval *rax, m_simstop *stop, m_simval *rdi);
/* ext_run with the arguments of in placed as XC.ct says: integers in rdi ..., floats in xmm0 ... */
static bool ext_run_f(const g_mod *g, m_mod *m, l_out *lo, g_arena *a, m_func *fn, const uint64_t *in, unsigned nin, bool framed,
                      m_simval *rax) {
    arg_kinds = XC.ct;
    bool ok = sim_ints(g, m, lo, a, fn, in, nin, framed, rax, nullptr, nullptr);
    arg_kinds = nullptr;
    return ok;
}

static bool ext_run(const g_mod *g, m_mod *m, l_out *lo, g_arena *a, m_func *fn, const uint64_t *in, unsigned nin, bool framed,
                    m_simval *rax) {
    return sim_ints(g, m, lo, a, fn, in, nin, framed, rax, nullptr, nullptr);
}
/* Calls to externs, which g_run does not run: a narrow result comes back with its upper
 * bits set (as SysV allows) and the caller must see it zero-extended, whatever its word says;
 * a narrow argument goes widened to 32 bits as its word says - checked against C types
 * written here, in mixed places, with the sign bits set and clear - and is refused without
 * one; a tail call to an extern is still refused. */
static void test_extern_calls(void) {
    static const char text[] = "gir 1 ptrbits=64\n"
                               "extern @ext(i64, st) -> (i8 sext, i32, st)\n"
                               "extern @takes8(i8, st) -> (st)\n"
                               "extern @mix(i8 zext, i64, i8 sext, i16 zext, i16 sext, i1 zext, st) -> (st)\n"
                               "extern @sbool(i1 sext, st) -> (st)\n"
                               "extern @short_list(i8 sext) -> ()\n"
                               "extern @fx(f64, i64, f32, i32, st) -> (f64, i64, st)\n"
                               "extern @fy(f32, st) -> (f32, f32, st)\n"
                               "extern @f3(st) -> (f64, f64, f64, st)\n"
                               "func @usef(%a: f64, %b: i64, %c: f32, %d: i32, $s) -> (f64, i64, f32, f32, st) {\n"
                               "  %x: f64, %y: i64, $t = call @fx(%a, %b, %c, %d, $s)\n"
                               "  %p: f32, %q: f32, $u = call @fy(%c, $t)\n"
                               "  return %x, %y, %q, %p, $u\n}\n"
                               "func @three(%a: f64, $s) -> (f64, st) {\n  %x: f64, %y: f64, %z: f64, $t = call @f3($s)\n  return %x, $t\n}\n"
                               "func @use(%a: i64, $s) -> (i64, st) {\n"
                               "  %x: i8, %y: i32, $t = call @ext(%a, $s)\n"
                               "  %xw: i64 = zext %x\n  %yw: i64 = zext %y\n  %r: i64 = add %xw, %yw\n"
                               "  return %r, $t\n}\n"
                               "func @narrow(%a: i8, $s) -> (st) {\n  $t = call @takes8(%a, $s)\n  return $t\n}\n"
                               "func @calls_mix(%a: i8, %b: i64, %c: i8, %d: i16, %e: i16, %f: i1, $s) -> (st) {\n"
                               "  $t = call @mix(%a, %b, %c, %d, %e, %f, $s)\n  return $t\n}\n"
                               "func @tail_mix(%a: i8, %b: i64, %c: i8, %d: i16, %e: i16, %f: i1, $s) -> (st) {\n"
                               "  tailcall @mix(%a, %b, %c, %d, %e, %f, $s)\n}\n"
                               "func @calls_sbool(%a: i1, $s) -> (st) {\n  $t = call @sbool(%a, $s)\n  return $t\n}\n"
                               /* more arguments than the extern has (the verifier would refuse it) */
                               "func @calls_short(%a: i8, %b: i8, $s) -> (st) {\n  $t = call @short_list(%a, %b, $s)\n  return $t\n}\n";
    g_mod g;
    CHECK(g_parse_mod(&g, text, sizeof text - 1, nullptr) == G_OK);
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    l_out lo;
    g_sym use = {0}, narrow = {0}, mix = {0}, tail = {0}, sbool = {0}, shortl = {0}, usef = {0}, three = {0};
    CHECK(g_mod_find_sym(&g, "usef", 4, &usef) == G_OK && g_mod_find_sym(&g, "three", 5, &three) == G_OK);
    CHECK(g_mod_find_sym(&g, "use", 3, &use) == G_OK && g_mod_find_sym(&g, "narrow", 6, &narrow) == G_OK &&
          g_mod_find_sym(&g, "calls_mix", 9, &mix) == G_OK && g_mod_find_sym(&g, "tail_mix", 8, &tail) == G_OK &&
          g_mod_find_sym(&g, "calls_sbool", 11, &sbool) == G_OK && g_mod_find_sym(&g, "calls_short", 11, &shortl) == G_OK);
    CHECK(lower_with(&g, &m, &a, &lo) == G_OK);
    CHECK(lo.funcs[use.i] != nullptr && lo.funcs[mix.i] != nullptr && lo.funcs[narrow.i] == nullptr && lo.funcs[tail.i] == nullptr);
    CHECK(lo.funcs[sbool.i] == nullptr && lo.funcs[shortl.i] == nullptr);
    CHECK(lo.funcs[usef.i] != nullptr && lo.funcs[three.i] == nullptr);
    CHECK(lo.nrefused == 5);
    for (uint32_t k = 0; k < lo.nrefused; k++) {
        const char *why = lo.refused[k].why;
        bool ok = lo.refused[k].sym == tail.i    ? strstr(why, "a tail call to an extern") != nullptr
                  : lo.refused[k].sym == three.i ? strstr(why, "more than two results") != nullptr
                                                 : strstr(why, "says no extension") != nullptr;
        CHECK(ok);
        if (!ok) fprintf(stderr, "lower_test: extern refusal %u: %s\n", k, why);
    }
    for (int framed = 0; framed < 2; framed++) {
        m_simval rax;
        if (lo.funcs[use.i]) {
            const uint64_t in[] = {5};
            CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[use.i], in, 1, framed, &rax));
            CHECK(rax.d == ~0ull && rax.v == 0x12 + 0x34);
        }
        if (lo.funcs[usef.i]) { /* floats in xmm0 and xmm1 both ways, integers beside them in rdi rsi, rax */
            const uint64_t in[] = {0xc00921fb54442d18ull, 0x123456789ull, 0x5a5a5a5abf800000ull, 0xfffffffeull};
            XC = (typeof(XC)){"fx", 4, {C_DOUBLE, C_LONG, C_FLOAT, C_UINT}, {0}, 0, 0};
            memcpy(XC.want, in, sizeof in);
            CHECK(ext_run_f(&g, &m, &lo, &a, lo.funcs[usef.i], in, 4, framed, &rax));
            CHECK(XC.calls == 1 && XC.bad == 0);
            XC.name = nullptr;
            CHECK(rax.d == ~0ull && rax.v == 0xdeadbeefcafe0012ull);
            CHECK(last_regs[T_XMM0].d == ~0ull && last_regs[T_XMM0].v == 0x400921fb54442d18ull);
            CHECK((last_regs[T_XMM0 + 1].d & 0xffffffff) == 0xffffffff && (uint32_t)last_regs[T_XMM0 + 1].v == 0x3fc00000u);
            CHECK((last_regs[T_XMM0 + 2].d & 0xffffffff) == 0xffffffff && (uint32_t)last_regs[T_XMM0 + 2].v == 0x54442d18u);
        }
        if (!lo.funcs[mix.i]) continue;
        static const uint64_t ins[][6] = {
            {0x80, 0xfedcba9876543210ull, 0xff, 0x8000, 0xffff, 1},
            {0x7f, 5, 0x80, 0x7fff, 0x8000, 0},
            {0xff, 0x8000000000000000ull, 0x7f, 0xffff, 0x7fff, 1},
            {0, 0, 0x01, 0, 0, 0},
        };
        for (unsigned c = 0; c < sizeof ins / sizeof ins[0]; c++) {
            XC = (typeof(XC)){"mix", 6, {C_UCHAR, C_LONG, C_SCHAR, C_USHORT, C_SSHORT, C_BOOL}, {0}, 0, 0};
            memcpy(XC.want, ins[c], sizeof ins[c]);
            CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[mix.i], ins[c], 6, framed, &rax));
            CHECK(XC.calls == 1 && XC.bad == 0);
            if (XC.bad) fprintf(stderr, "lower_test: @calls_mix case %u (%s)\n", c, framed ? "framed" : "lowered");
            XC.name = nullptr;
        }
    }
    g_arena_free(&a);
    m_mod_free(&m);
    g_mod_free(&g);
}

/* A function marked export is called by C, which leaves the bits above a narrow argument
 * undefined (SysV): with those bits set, it must give what the same values clean give, and its
 * narrow result comes back zero-extended; the same body without export reads the dirt (so the
 * dirt reaches it). Floats and i128 are lowered on export; byval aligned > 16 and tailcalls
 * involving C-ABI functions are refused. */
static void test_export_calls(void) {
    static const char text[] = "gir 1 ptrbits=64\n"
        "struct @Over { 0: i64 } size=32 align=32\n"
#define SUM6(name, attr)                                                                            \
    "func @" name "(%a: i8, %b: i16, %c: i32, %d: i1, %e: i64, %f: i8) -> (i64)" attr " {\n"         \
    "  %aw: i64 = zext %a\n  %bw: i64 = zext %b\n  %cw: i64 = zext %c\n  %dw: i64 = zext %d\n"        \
    "  %fw: i64 = sext %f\n  %s1: i64 = add %aw, %bw\n  %s2: i64 = add %s1, %cw\n"                   \
    "  %s3: i64 = add %s2, %dw\n  %s4: i64 = add %s3, %e\n  %s5: i64 = add %s4, %fw\n  return %s5\n}\n"
        SUM6("sum6", " export") SUM6("inner", "")
#undef SUM6
        "func @neg8(%a: i8, $s) -> (i8, st) export {\n  %z: i8 = const 0\n  %r: i8 = sub %z, %a\n  return %r, $s\n}\n"
        "func @wide(%a: i128) -> (i128) export {\n  return %a\n}\n"
        "func @fl(%a: f64) -> (f64) export {\n  return %a\n}\n"
        "func @over(%a: ptr byval @Over) -> () export {\n  return\n}\n"
        "func @tc_callee(%a: i64, $s) -> (i64, st) cabi {\n  return %a, $s\n}\n"
        "func @tc_caller(%a: i64, $s) -> (i64, st) {\n  tailcall @tc_callee(%a, $s)\n}\n";
    g_mod g;
    CHECK(g_parse_mod(&g, text, sizeof text - 1, nullptr) == G_OK);
    CHECK(g_verify(&g, nullptr, nullptr) == G_OK);
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    l_out lo;
    g_sym sum6 = {0}, inner = {0}, neg8 = {0}, wide = {0}, fl = {0}, over = {0}, tcc = {0};
    CHECK(g_mod_find_sym(&g, "sum6", 4, &sum6) == G_OK && g_mod_find_sym(&g, "inner", 5, &inner) == G_OK &&
          g_mod_find_sym(&g, "neg8", 4, &neg8) == G_OK && g_mod_find_sym(&g, "wide", 4, &wide) == G_OK &&
          g_mod_find_sym(&g, "fl", 2, &fl) == G_OK && g_mod_find_sym(&g, "over", 4, &over) == G_OK &&
          g_mod_find_sym(&g, "tc_caller", 9, &tcc) == G_OK);
    CHECK(lower_with(&g, &m, &a, &lo) == G_OK);
    CHECK(lo.funcs[sum6.i] != nullptr && lo.funcs[inner.i] != nullptr && lo.funcs[neg8.i] != nullptr);
    CHECK(lo.funcs[wide.i] != nullptr && lo.funcs[fl.i] != nullptr);
    CHECK(lo.funcs[over.i] == nullptr && lo.funcs[tcc.i] == nullptr);
    CHECK(lo.nrefused == 2);
    for (uint32_t k = 0; k < lo.nrefused; k++) {
        bool ok = lo.refused[k].sym == over.i ? strcmp(lo.refused[k].why, L_WHY_BYVAL_ALIGN) == 0
                                              : strstr(lo.refused[k].why, "tail call involving a C-ABI function") != nullptr;
        CHECK(ok);
        if (!ok) fprintf(stderr, "lower_test: export refusal %u: %s\n", k, lo.refused[k].why);
    }
    /* i8 0x85, i16 0x8001, i32 0x80000001, i1 1, i64 5, i8 -1 */
    static const uint64_t clean[6] = {0x85, 0x8001, 0x80000001, 1, 5, 0xff};
    static const uint64_t dirty[6] = {0xffffffffffffff85ull, 0xdeadbeef00008001ull, 0xffffffff80000001ull,
                                      0xabcdef0000000001ull, 5, 0x12345678abcdefffull};
    const uint64_t want = 0x85 + 0x8001 + 0x80000001ull + 1 + 5 - 1;
    for (int framed = 0; framed < 2; framed++) {
        m_simval rax;
        if (!lo.funcs[sum6.i] || !lo.funcs[neg8.i] || !lo.funcs[inner.i]) break;
        CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[sum6.i], clean, 6, framed, &rax) && rax.v == want);
        CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[sum6.i], dirty, 6, framed, &rax) && rax.d == ~0ull && rax.v == want);
        if (rax.v != want) fprintf(stderr, "lower_test: @sum6 (%s) gave 0x%llx\n", framed ? "framed" : "lowered", (unsigned long long)rax.v);
        CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[inner.i], clean, 6, framed, &rax) && rax.v == want);
        bool r = ext_run(&g, &m, &lo, &a, lo.funcs[inner.i], dirty, 6, framed, &rax);
        CHECK(!r || rax.v != want);
        const uint64_t in8[] = {0xffffffffffffff01ull};
        CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[neg8.i], in8, 1, framed, &rax) && rax.d == ~0ull && rax.v == 0xff);
    }
    g_arena_free(&a);
    m_mod_free(&m);
    g_mod_free(&g);
}

/* ---- SysV AMD64 ABI simulator tests (structs, stack args, callbacks, calli.c) ------------ */

static unsigned sv_calls, sv_bad;

static uint64_t sv_rd(sim *h, uint64_t addr, unsigned n) {
    unsigned char *dp = nullptr, *b = mem_at(h, addr, n, &dp);
    if (!b || !dp) {
        sv_bad++;
        fprintf(stderr, "lower_test: sv_rd failed at 0x%llx (%u bytes)\n", (unsigned long long)addr, n);
        return 0;
    }
    uint64_t v = 0;
    for (unsigned k = 0; k < n; k++) {
        if (dp[k] != 0xff) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_rd undef byte %u at 0x%llx\n", k, (unsigned long long)addr);
        }
        v |= (uint64_t)b[k] << (8 * k);
    }
    return v;
}

static void sv_check_hook(sim *h, const char *name, const m_simval *regs, uint64_t stk_base) {
    sv_calls++;
    if (strcmp(name, "sv_is") == 0) {
        uint64_t want_rdi = 0x11223344ull | (0x3fc00000ull << 32);
        uint64_t want_xmm0 = 0x400921fb54442d18ull;
        if (regs[T_RDI].v != want_rdi || regs[T_RDI].d != ~0ull || regs[T_XMM0].v != want_xmm0 || regs[T_XMM0].d != ~0ull) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_is mismatch: rdi=0x%llx xmm0=0x%llx\n",
                    (unsigned long long)regs[T_RDI].v, (unsigned long long)regs[T_XMM0].v);
        }
    } else if (strcmp(name, "sv_rev") == 0) {
        if (regs[T_R9].v != 0x77 || regs[T_R9].d != ~0ull || sv_rd(h, stk_base + 0, 8) != 0xaa11 || sv_rd(h, stk_base + 8, 8) != 0xbb22) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_rev mismatch: r9=0x%llx\n", (unsigned long long)regs[T_R9].v);
        }
    } else if (strcmp(name, "sv_pu") == 0) {
        if (regs[T_RDI].v != 0x55 || regs[T_RDI].d != ~0ull || sv_rd(h, stk_base + 0, 1) != 0x12 || sv_rd(h, stk_base + 1, 4) != 0x3456789a) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_pu mismatch: rdi=0x%llx\n", (unsigned long long)regs[T_RDI].v);
        }
    } else if (strcmp(name, "sv_stk_i128") == 0) {
        if (sv_rd(h, stk_base + 0, 8) != 7 || sv_rd(h, stk_base + 16, 8) != 0x1111222233334444ull ||
            sv_rd(h, stk_base + 24, 8) != 0x5555666677778888ull) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_stk_i128 mismatch\n");
        }
    } else if (strcmp(name, "sv_stk_a16") == 0) {
        if (sv_rd(h, stk_base + 0, 8) != 7 || sv_rd(h, stk_base + 16, 8) != 0xdeadc0de12345678ull) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_stk_a16 mismatch\n");
        }
    } else if (strcmp(name, "sv_nc") == 0) {
        if ((regs[T_RDI].v & 0xff) != 0xab || regs[T_RSI].v != 0x99 || regs[T_RSI].d != ~0ull) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_nc mismatch: rdi=0x%llx rsi=0x%llx\n",
                    (unsigned long long)regs[T_RDI].v, (unsigned long long)regs[T_RSI].v);
        }
    } else if (strcmp(name, "sv_ncf") == 0) {
        if ((regs[T_XMM0].v & 0xffffffffu) != 0x40400000u || regs[T_XMM0 + 1].v != 0x400921fb54442d18ull) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_ncf mismatch: xmm0=0x%llx xmm1=0x%llx\n",
                    (unsigned long long)regs[T_XMM0].v, (unsigned long long)regs[T_XMM0 + 1].v);
        }
    } else if (strcmp(name, "sv_fp") == 0) {
        if ((uint32_t)regs[T_RDI].v != 0xffffff80u || (uint32_t)regs[T_RSI].v != 0x80u ||
            (uint32_t)regs[T_RDX].v != 0xffff8000u || (uint32_t)regs[T_RCX].v != 0x8000u ||
            (uint32_t)regs[T_R8].v != 1u || sv_rd(h, stk_base + 0, 8) != 0xffffffffffffff80ull ||
            sv_rd(h, stk_base + 8, 8) != 0xffffffffffff8000ull) {
            sv_bad++;
            fprintf(stderr, "lower_test: sv_fp mismatch: rdi=0x%llx rsi=0x%llx rdx=0x%llx rcx=0x%llx r8=0x%llx\n",
                    (unsigned long long)regs[T_RDI].v, (unsigned long long)regs[T_RSI].v,
                    (unsigned long long)regs[T_RDX].v, (unsigned long long)regs[T_RCX].v,
                    (unsigned long long)regs[T_R8].v);
        }
    }
}

/* Checks L_F_PRESERVE_NONE: 10-arg internal tail-call chain and recursion with an
 * exported SysV wrapper. Verifies allocation checker, simulator agreement with g_run,
 * SysV callee-saved preservation in the export wrapper, and no r12..r15 save in internal callees. */
static void test_preserve_none(void) {
    static const char src[] =
        "gir 1 ptrbits=64\n"
        "func @pn_step(%k: i64, %a1: i64, %a2: i64, %a3: i64, %a4: i64, %a5: i64, %a6: i64, %a7: i64, %a8: i64, %a9: i64, $s) -> (i64, st) {\n"
        "  %z: i64 = const 0\n"
        "  %one: i64 = const 1\n"
        "  %done: i1 = icmp.eq %k, %z\n"
        "  if %done {\n"
        "    %s1: i64 = add %a1, %a2\n"
        "    %s2: i64 = add %a3, %a4\n"
        "    %s3: i64 = add %a5, %a6\n"
        "    %s4: i64 = add %a7, %a8\n"
        "    %t1: i64 = add %s1, %s2\n"
        "    %t2: i64 = add %s3, %s4\n"
        "    %t3: i64 = add %t1, %t2\n"
        "    %res: i64 = add %t3, %a9\n"
        "    return %res, $s\n"
        "  } else {\n"
        "    yield\n"
        "  }\n"
        "  %nk: i64 = sub %k, %one\n"
        "  %na1: i64 = add %a1, %a9\n"
        "  %na6: i64 = xor %a6, %k\n"
        "  %na9: i64 = add %a9, %a6\n"
        "  tailcall @pn_step(%nk, %a2, %a3, %a4, %a5, %na6, %a7, %a8, %na9, %na1, $s)\n"
        "}\n"
        "func @pn_mid(%k: i64, %x: i64, $s) -> (i64, st) {\n"
        "  %c2: i64 = const 2\n"
        "  %c3: i64 = const 3\n"
        "  %c4: i64 = const 4\n"
        "  %c5: i64 = const 5\n"
        "  %c6: i64 = const 6\n"
        "  %c7: i64 = const 7\n"
        "  %c8: i64 = const 8\n"
        "  %c9: i64 = const 9\n"
        "  %r: i64, $s1 = call @pn_step(%k, %x, %c2, %c3, %c4, %c5, %c6, %c7, %c8, %c9, $s)\n"
        "  return %r, $s1\n"
        "}\n"
        "func @pn_cb_tail(%a: i64, %b: i64, $s) -> (i64, st) {\n"
        "  %r: i64 = xor %a, %b\n"
        "  return %r, $s\n"
        "}\n"
        "func @pn_cb(%a: i64, %b: i64, $s) -> (i64, st) {\n"
        "  tailcall @pn_cb_tail(%a, %b, $s)\n"
        "}\n"
        "func @pn_wrap(%k: i64, %x: i64, $s) -> (i64, st) export {\n"
        "  %c2: i64 = const 2\n"
        "  %c3: i64 = const 3\n"
        "  %c4: i64 = const 4\n"
        "  %c5: i64 = const 5\n"
        "  %c6: i64 = const 6\n"
        "  %c7: i64 = const 7\n"
        "  %c8: i64 = const 8\n"
        "  %c9: i64 = const 9\n"
        "  %r1: i64, $s1 = call @pn_step(%k, %x, %c2, %c3, %c4, %c5, %c6, %c7, %c8, %c9, $s)\n"
        "  %r2: i64, $s2 = call @pn_step(%k, %r1, %c9, %c8, %c7, %c6, %c5, %c4, %c3, %c2, $s1)\n"
        "  %sum: i64 = add %r1, %r2\n"
        "  return %sum, $s2\n"
        "}\n"
        "func @pn_wrap2(%k: i64, %x: i64, $s) -> (i64, st) export {\n"
        "  %r1: i64, $s1 = call @pn_mid(%k, %x, $s)\n"
        "  %fp: ptr = symaddr @pn_cb\n"
        "  %r2: i64, $s2 = calli %fp(%k, %x, $s1)\n"
        "  %sum: i64 = add %r1, %r2\n"
        "  return %sum, $s2\n"
        "}\n";
    g_mod g;
    g_arena a;
    g_arena_init(&a, 0);
    g_memsink d;
    g_memsink_init(&d, &a);
    CHECK(g_parse_mod(&g, src, sizeof(src) - 1, &d.sink) == G_OK);
    CHECK(g_verify(&g, &d.sink, nullptr) == G_OK);
    g_sym step_s, mid_s, cb_s, cb_tail_s, wrap_s, wrap2_s;
    CHECK(g_mod_find_sym(&g, "pn_step", 7, &step_s) == G_OK);
    CHECK(g_mod_find_sym(&g, "pn_mid", 6, &mid_s) == G_OK);
    CHECK(g_mod_find_sym(&g, "pn_cb", 5, &cb_s) == G_OK);
    CHECK(g_mod_find_sym(&g, "pn_cb_tail", 10, &cb_tail_s) == G_OK);
    CHECK(g_mod_find_sym(&g, "pn_wrap", 7, &wrap_s) == G_OK);
    CHECK(g_mod_find_sym(&g, "pn_wrap2", 8, &wrap2_s) == G_OK);
    bool *exported = calloc(g.syms.len + 1, sizeof *exported);
    CHECK(exported != nullptr);
    exported[wrap_s.i] = true;
    exported[wrap2_s.i] = true;

    m_mod mm;
    CHECK(m_mod_init(&mm, t_x64_target()) == G_OK);
    l_out lo;
    CHECK(l_x64_lower_ex(&g, &mm, exported, L_F_PRESERVE_NONE | lower_flags, &a, &lo) == G_OK);
    CHECK(lo.nrefused == 0);
    CHECK(lo.pn != nullptr && lo.pn[step_s.i] && lo.pn[mid_s.i] && !lo.pn[wrap_s.i] && !lo.pn[wrap2_s.i] &&
          !lo.pn[cb_s.i] && !lo.pn[cb_tail_s.i]);

    m_func *fs[16] = {nullptr};
    bool pn_saved_r12_15 = false;
    bool mid_saved_r12_15 = false;
    bool wrap_saved_r12_15 = false;
    bool wrap2_saved_r12_15 = false;
    for (uint32_t s = 0; s < g.syms.len; s++) {
        if (!lo.funcs[s]) continue;
        CHECK(m_verify_func(&mm, lo.funcs[s], false, nullptr, nullptr) == G_OK);
        m_alloc_out ao;
        CHECK(m_alloc_scan(&mm, lo.funcs[s], &a, &ao) == G_OK && !ao.refused);
        CHECK(m_check(&mm, lo.funcs[s], ao.f2, ao.origin, ao.param_loc, nullptr, nullptr) == G_OK);
        uint32_t ff = (lo.pn && lo.pn[s]) ? L_F_PRESERVE_NONE : 0u;
        l_frame_out fo;
        CHECK(l_x64_frame_ex(&mm, ao.f2, ff, &a, &fo) == G_OK && !fo.refused);
        fs[s] = fo.f3;
        /* Inspect prologue CFI offsets to confirm r12..r15 save policy */
        for (uint32_t i = 0; i < fo.f3->insts.len; i++) {
            const m_inst *in = m_func_inst(fo.f3, i);
            if (in->op != M_OP_CFI || in->cc != M_CFI_OFFSET) continue;
            int64_t r = m_func_opnd(fo.f3, in->ops)->imm;
            if (r == T_R12 || r == T_R13 || r == T_R14 || r == T_R15) {
                if (s == step_s.i) pn_saved_r12_15 = true;
                if (s == mid_s.i) mid_saved_r12_15 = true;
                if (s == wrap_s.i) wrap_saved_r12_15 = true;
                if (s == wrap2_s.i) wrap2_saved_r12_15 = true;
            }
        }
    }
    CHECK(!pn_saved_r12_15);
    CHECK(!mid_saved_r12_15);
    CHECK(wrap_saved_r12_15);
    CHECK(wrap2_saved_r12_15);

    /* Differential check against g_run with callee-saved preservation verified by came_back */
    g_runner gr;
    CHECK(g_run_init(&gr, &g) == G_OK);
    uint64_t *symaddr = calloc(mm.syms.len + 1, sizeof *symaddr);
    CHECK(symaddr != nullptr);
    for (uint32_t k = 0; k < mm.syms.len; k++) symaddr[k] = (1ull << 45) + 16ull * k;
    static const uint64_t ks[] = {0, 1, 5, 12};
    static const uint64_t xs[] = {0, 7, 0x12345678ULL};
    const g_sym wraps[2] = {wrap_s, wrap2_s};
    for (size_t iw = 0; iw < 2; iw++) {
        for (size_t ik = 0; ik < sizeof(ks) / sizeof(ks[0]); ik++) {
            for (size_t ix = 0; ix < sizeof(xs) / sizeof(xs[0]); ix++) {
                g_word inw[3] = {{ks[ik], 0}, {xs[ix], 0}, {0, 0}}, outw[2] = {{0, 0}, {0, 0}};
                g_run_out go;
                g_run_limits lim = {1000000, 0, 0};
                CHECK(g_run_call(&gr, wraps[iw], inw, 3, outw, 2, &lim, &go) == G_OK && go.end == G_RUN_RETURNED);

                smem sm = {.next = SIM_FIRST};
                sim h = {&g, &mm, &lo, g.syms.len, g.syms.len + 1, g.syms.len + 2, symaddr, &sm, 0, false, false, true,
                         fs, true, nullptr, 0};
                stk_reset();
                uint64_t sp0 = STK_TOP - 8;
                m_simval p[T_NPREGS] = {0}, entry[T_NPREGS];
                p[T_RSP] = (m_simval){sp0, ~0ull, 0, 0};
                CHECK(put_mark(&h, sp0, RET_MARK));
                p[T_RDI] = (m_simval){ks[ik], ~0ull, 0, 0};
                p[T_RSI] = (m_simval){xs[ix], ~0ull, 0, 0};
                for (unsigned k = 0; k < NCS; k++) p[callee_saved[k]] = (m_simval){0x0c5e000000000000ull + k, ~0ull, 0, 0};
                memcpy(entry, p, sizeof entry);
                uint64_t steps = 0;
                m_simstop st = run_func(&h, fs[wraps[iw].i], p, &steps, 0);
                CHECK(st == M_SIM_RET);
                CHECK(came_back(&h, p, entry, sp0));
                CHECK(p[T_RAX].d == ~0ull && p[T_RAX].v == outw[0].lo);
                smem_free(&sm);
            }
        }
    }
    free(symaddr);
    g_run_free(&gr);
    m_mod_free(&mm);
    free(exported);
    g_arena_free(&a);
    g_mod_free(&g);
}

static void test_sysv_abi(void) {
    static const char text1[] =
        "gir 1 ptrbits=64\n"
        "struct @IS { 0: i32, 4: f32 } size=8 align=4\n"
        "struct @I16 { 0: i64, 8: i64 } size=16 align=8\n"
        "struct @S24 { 0: i64, 8: i64, 16: i64 } size=24 align=8\n"
        "struct @PU { 0: i8, 1: i32 } size=5 align=1\n"
        "struct @A16 { 0: i64 } size=16 align=16\n"
        "struct @NC { 0: i8 } size=16 align=16\n"
        "struct @NCF { 0: f32 } size=16 align=16\n"
        "struct @S3 { 0: i8, 1: i8, 2: i8 } size=3 align=1\n"
        "struct @S12 { 0: f32, 4: f32, 8: f32 } size=12 align=4\n"
        "struct @S17 { 0: i64, 8: i64, 16: i8 } size=17 align=1\n"
        "struct @S80 { 0: i64(10) } size=80 align=8\n"
        "extern @sv_is(ptr byval @IS, f64, st) -> (st)\n"
        "extern @sv_rev(i64, i64, i64, i64, i64, ptr byval @I16, i64, st) -> (st)\n"
        "extern @sv_pu(ptr byval @PU, i64, st) -> (st)\n"
        "extern @sv_stk_i128(i64, i64, i64, i64, i64, i64, i64, i128, st) -> (st)\n"
        "extern @sv_stk_a16(i64, i64, i64, i64, i64, i64, i64, ptr byval @A16, st) -> (st)\n"
        "extern @sv_nc(ptr byval @NC, i64, st) -> (st)\n"
        "extern @sv_ncf(ptr byval @NCF, f64, st) -> (st)\n"
        "extern @sv_fp(i8 sext, i8 zext, i16 sext, i16 zext, i1 zext, i64, i8 sext, i16 sext, st) -> (st)\n"
        "\n"
        "func @t_ext($s) -> (i64, st) {\n"
        "  %p_is: ptr, $s1 = slot $s size=8 align=4\n"
        "  %ci32: i32 = const 0x11223344\n"
        "  $s2 = store %p_is, %ci32, $s1 align=4\n"
        "  %cf32: f32 = const 0x1.8p+0\n"
        "  %o4: i64 = const 4\n"
        "  %p_is4: ptr = ptradd %p_is, %o4\n"
        "  $s3 = store %p_is4, %cf32, $s2 align=4\n"
        "  %pi: f64 = const 0x1.921fb54442d18p+1\n"
        "  $s4 = call @sv_is(%p_is, %pi, $s3)\n"
        "\n"
        "  %p_i16: ptr, $s5 = slot $s4 size=16 align=8\n"
        "  %ca: i64 = const 0xaa11\n"
        "  $s6 = store %p_i16, %ca, $s5 align=8\n"
        "  %o8: i64 = const 8\n"
        "  %p_i16_8: ptr = ptradd %p_i16, %o8\n"
        "  %cb: i64 = const 0xbb22\n"
        "  $s7 = store %p_i16_8, %cb, $s6 align=8\n"
        "  %c1: i64 = const 1\n"
        "  %c2: i64 = const 2\n"
        "  %c3: i64 = const 3\n"
        "  %c4: i64 = const 4\n"
        "  %c5: i64 = const 5\n"
        "  %c77: i64 = const 0x77\n"
        "  $s8 = call @sv_rev(%c1, %c2, %c3, %c4, %c5, %p_i16, %c77, $s7)\n"
        "\n"
        "  %p_pu: ptr, $s9 = slot $s8 size=5 align=1\n"
        "  %pu0: i8 = const 0x12\n"
        "  $s10 = store %p_pu, %pu0, $s9 align=1\n"
        "  %p_pu1: ptr = ptradd %p_pu, %c1\n"
        "  %pu1: i32 = const 0x3456789a\n"
        "  $s11 = store %p_pu1, %pu1, $s10 align=1\n"
        "  %c55: i64 = const 0x55\n"
        "  $s12 = call @sv_pu(%p_pu, %c55, $s11)\n"
        "\n"
        "  %c6: i64 = const 6\n"
        "  %c7: i64 = const 7\n"
        "  %w128: i128 = const 0x55556666777788881111222233334444\n"
        "  $s13 = call @sv_stk_i128(%c1, %c2, %c3, %c4, %c5, %c6, %c7, %w128, $s12)\n"
        "\n"
        "  %p_a16: ptr, $s14 = slot $s13 size=16 align=16\n"
        "  %ca16: i64 = const 0xdeadc0de12345678\n"
        "  $s15 = store %p_a16, %ca16, $s14 align=16\n"
        "  $s16 = call @sv_stk_a16(%c1, %c2, %c3, %c4, %c5, %c6, %c7, %p_a16, $s15)\n"
        "\n"
        "  %p_nc: ptr, $s17 = slot $s16 size=16 align=16\n"
        "  %cnc: i8 = const 0xab\n"
        "  $s18 = store %p_nc, %cnc, $s17 align=16\n"
        "  %c99: i64 = const 0x99\n"
        "  $s19 = call @sv_nc(%p_nc, %c99, $s18)\n"
        "\n"
        "  %p_ncf: ptr, $s20 = slot $s19 size=16 align=16\n"
        "  %cf3: f32 = const 0x1.8p+1\n"
        "  $s21 = store %p_ncf, %cf3, $s20 align=16\n"
        "  $s22 = call @sv_ncf(%p_ncf, %pi, $s21)\n"
        "\n"
        "  %fp: ptr = symaddr @sv_fp\n"
        "  %n8: i8 = const 0x80\n"
        "  %n16: i16 = const 0x8000\n"
        "  %n1: i1 = const 1\n"
        "  $s23 = calli.c %fp(%n8 sext, %n8 zext, %n16 sext, %n16 zext, %n1 zext, %c6, %n8 sext, %n16 sext, $s22)\n"
        "  return %c1, $s23\n}\n"
        "\n";
    static const char text2[] =
        "func @sv_sret24(%out: ptr sret @S24, %a: i64, $s) -> (st) export {\n"
        "  $s1 = store %out, %a, $s align=8\n"
        "  %o8: i64 = const 8\n"
        "  %p8: ptr = ptradd %out, %o8\n"
        "  %b: i64 = add %a, %o8\n"
        "  $s2 = store %p8, %b, $s1 align=8\n"
        "  %o16: i64 = const 16\n"
        "  %p16: ptr = ptradd %out, %o16\n"
        "  %c: i64 = add %a, %o16\n"
        "  $s3 = store %p16, %c, $s2 align=8\n"
        "  return $s3\n}\n"
        "\n"
        "func @t_sret24_rax($s) -> (i64, st) {\n"
        "  %p: ptr, $s1 = slot $s size=24 align=8\n"
        "  %c: i64 = const 100\n"
        "  $s2 = call @sv_sret24(%p, %c, $s1)\n"
        "  %v0: i64, $s3 = load %p, $s2 align=8\n"
        "  %o8: i64 = const 8\n"
        "  %p8: ptr = ptradd %p, %o8\n"
        "  %v1: i64, $s4 = load %p8, $s3 align=8\n"
        "  %o16: i64 = const 16\n"
        "  %p16: ptr = ptradd %p, %o16\n"
        "  %v2: i64, $s5 = load %p16, $s4 align=8\n"
        "  %r1: i64 = add %v0, %v1\n"
        "  %r2: i64 = add %r1, %v2\n"
        "  return %r2, $s5\n}\n"
        "\n"
        "func @f_s3(%out: ptr sret @S3, %in: ptr byval @S3, $s) -> (st) cabi {\n"
        "  %c1: i64 = const 1\n"
        "  %c2: i64 = const 2\n"
        "  %a: i8, $s1 = load %in, $s align=1\n"
        "  %p1: ptr = ptradd %in, %c1\n"
        "  %b: i8, $s2 = load %p1, $s1 align=1\n"
        "  %p2: ptr = ptradd %in, %c2\n"
        "  %c: i8, $s3 = load %p2, $s2 align=1\n"
        "  $s4 = store %out, %c, $s3 align=1\n"
        "  %q1: ptr = ptradd %out, %c1\n"
        "  $s5 = store %q1, %b, $s4 align=1\n"
        "  %q2: ptr = ptradd %out, %c2\n"
        "  $s6 = store %q2, %a, $s5 align=1\n"
        "  return $s6\n}\n"
        "\n"
        "func @f_s12(%out: ptr sret @S12, %in: ptr byval @S12, $s) -> (st) cabi {\n"
        "  %c4: i64 = const 4\n"
        "  %c8: i64 = const 8\n"
        "  %a: f32, $s1 = load %in, $s align=4\n"
        "  %p1: ptr = ptradd %in, %c4\n"
        "  %b: f32, $s2 = load %p1, $s1 align=4\n"
        "  %p2: ptr = ptradd %in, %c8\n"
        "  %c: f32, $s3 = load %p2, $s2 align=4\n"
        "  $s4 = store %out, %c, $s3 align=4\n"
        "  %q1: ptr = ptradd %out, %c4\n"
        "  $s5 = store %q1, %b, $s4 align=4\n"
        "  %q2: ptr = ptradd %out, %c8\n"
        "  $s6 = store %q2, %a, $s5 align=4\n"
        "  return $s6\n}\n"
        "\n"
        "func @f_s17(%out: ptr sret @S17, %in: ptr byval @S17, $s) -> (st) cabi {\n"
        "  %c8: i64 = const 8\n"
        "  %c16: i64 = const 16\n"
        "  %a: i64, $s1 = load %in, $s align=1\n"
        "  %p1: ptr = ptradd %in, %c8\n"
        "  %b: i64, $s2 = load %p1, $s1 align=1\n"
        "  %p2: ptr = ptradd %in, %c16\n"
        "  %c: i8, $s3 = load %p2, $s2 align=1\n"
        "  $s4 = store %out, %b, $s3 align=1\n"
        "  %q1: ptr = ptradd %out, %c8\n"
        "  $s5 = store %q1, %a, $s4 align=1\n"
        "  %q2: ptr = ptradd %out, %c16\n"
        "  %k: i8 = const 1\n"
        "  %c2: i8 = add %c, %k\n"
        "  $s6 = store %q2, %c2, $s5 align=1\n"
        "  return $s6\n}\n"
        "\n";
    static const char text3[] =
        "func @f_s80(%out: ptr sret @S80, %in: ptr byval @S80, $s) -> (st) cabi {\n"
        "  %c72: i64 = const 72\n"
        "  %v0: i64, $s1 = load %in, $s align=8\n"
        "  %p72: ptr = ptradd %in, %c72\n"
        "  %v9: i64, $s2 = load %p72, $s1 align=8\n"
        "  $s3 = store %out, %v9, $s2 align=8\n"
        "  %q72: ptr = ptradd %out, %c72\n"
        "  $s4 = store %q72, %v0, $s3 align=8\n"
        "  return $s4\n}\n"
        "\n"
        "func @t_alias_and_cabi($s) -> (i64, st) {\n"
        "  %c1: i64 = const 1\n  %c2: i64 = const 2\n  %c4: i64 = const 4\n  %c8: i64 = const 8\n  %c16: i64 = const 16\n  %c72: i64 = const 72\n"
        "  %s3: ptr, $a0 = slot $s size=3 align=1\n"
        "  %b1: i8 = const 11\n  %b2: i8 = const 22\n  %b3: i8 = const 33\n"
        "  $a1 = store %s3, %b1, $a0 align=1\n"
        "  %s3_1: ptr = ptradd %s3, %c1\n  $a2 = store %s3_1, %b2, $a1 align=1\n"
        "  %s3_2: ptr = ptradd %s3, %c2\n  $a3 = store %s3_2, %b3, $a2 align=1\n"
        "  $a4 = call @f_s3(%s3, %s3, $a3)\n"
        "  %r0: i8, $a5 = load %s3, $a4 align=1\n"
        "  %r2: i8, $a6 = load %s3_2, $a5 align=1\n"
        "\n"
        "  %s12: ptr, $b0 = slot $a6 size=12 align=4\n"
        "  %fa: f32 = const 0x1p+0\n  %fb: f32 = const 0x1p+1\n  %fc: f32 = const 0x1.8p+1\n"
        "  $b1 = store %s12, %fa, $b0 align=4\n"
        "  %s12_4: ptr = ptradd %s12, %c4\n  $b2 = store %s12_4, %fb, $b1 align=4\n"
        "  %s12_8: ptr = ptradd %s12, %c8\n  $b3 = store %s12_8, %fc, $b2 align=4\n"
        "  %fp12: ptr = symaddr @f_s12\n"
        "  $b4 = calli.c %fp12(%s12 sret @S12, %s12 byval @S12, $b3)\n"
        "  %rf: f32, $b5 = load %s12, $b4 align=4\n"
        "  %ri: i32 = bitcast %rf\n"
        "\n"
        "  %s17: ptr, $d0 = slot $b5 size=17 align=1\n"
        "  %x1: i64 = const 0x111\n  %x2: i64 = const 0x222\n  %x3: i8 = const 5\n"
        "  $d1 = store %s17, %x1, $d0 align=1\n"
        "  %s17_8: ptr = ptradd %s17, %c8\n  $d2 = store %s17_8, %x2, $d1 align=1\n"
        "  %s17_16: ptr = ptradd %s17, %c16\n  $d3 = store %s17_16, %x3, $d2 align=1\n"
        "  $d4 = call @f_s17(%s17, %s17, $d3)\n"
        "  %y0: i64, $d5 = load %s17, $d4 align=1\n"
        "  %y2: i8, $d6 = load %s17_16, $d5 align=1\n"
        "\n"
        "  %s80: ptr, $e0 = slot $d6 size=80 align=8\n"
        "  %z0: i64 = const 0x1000\n  %z9: i64 = const 0x9000\n"
        "  $e1 = store %s80, %z0, $e0 align=8\n"
        "  %s80_72: ptr = ptradd %s80, %c72\n  $e2 = store %s80_72, %z9, $e1 align=8\n"
        "  $e3 = call @f_s80(%s80, %s80, $e2)\n"
        "  %w0: i64, $e4 = load %s80, $e3 align=8\n"
        "  %w9: i64, $e5 = load %s80_72, $e4 align=8\n"
        "\n"
        "  %t0: i64 = zext %r0\n  %t1: i64 = zext %r2\n  %t2: i64 = zext %ri\n  %t3: i64 = zext %y2\n"
        "  %u0: i64 = add %t0, %t1\n  %u1: i64 = add %u0, %t2\n  %u2: i64 = add %u1, %y0\n"
        "  %u3: i64 = add %u2, %t3\n  %u4: i64 = add %u3, %w0\n  %u5: i64 = add %u4, %w9\n"
        "  return %u5, $e5\n}\n";
    size_t l1 = sizeof text1 - 1, l2 = sizeof text2 - 1, l3 = sizeof text3 - 1;
    char *text = malloc(l1 + l2 + l3 + 1);
    if (!text) abort();
    memcpy(text, text1, l1);
    memcpy(text + l1, text2, l2);
    memcpy(text + l1 + l2, text3, l3 + 1);
    g_mod g;
    g_memsink dg;
    g_arena da;
    g_arena_init(&da, 0);
    g_memsink_init(&dg, &da);
    CHECK(g_parse_mod(&g, text, l1 + l2 + l3, &dg.sink) == G_OK);
    free(text);
    if (dg.len) fprintf(stderr, "lower_test: sysv parse: %.*s\n", (int)dg.len, dg.data);
    dg.len = 0;
    CHECK(g_verify(&g, &dg.sink, nullptr) == G_OK);
    if (dg.len) fprintf(stderr, "lower_test: sysv verify: %.*s\n", (int)dg.len, dg.data);
    g_arena_free(&da);

    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    l_out lo;
    CHECK(lower_with(&g, &m, &a, &lo) == G_OK);
    CHECK(lo.nrefused == 0);

    g_sym t_ext = {0}, sv_sret24 = {0}, t_sret24 = {0}, t_alias = {0};
    CHECK(g_mod_find_sym(&g, "t_ext", 5, &t_ext) == G_OK && g_mod_find_sym(&g, "sv_sret24", 9, &sv_sret24) == G_OK &&
          g_mod_find_sym(&g, "t_sret24_rax", 12, &t_sret24) == G_OK && g_mod_find_sym(&g, "t_alias_and_cabi", 16, &t_alias) == G_OK);

    sv_calls = 0;
    sv_bad = 0;
    SV_hook = sv_check_hook;
    for (int framed = 0; framed < 2; framed++) {
        m_simval rax;
        if (lo.funcs[t_ext.i]) CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[t_ext.i], nullptr, 0, framed, &rax) && rax.v == 1);
    }
    SV_hook = nullptr;
    CHECK(sv_calls == 16 && sv_bad == 0);

    /* MEMORY sret MUST return hidden pointer in %rax */
    for (int framed = 0; framed < 2; framed++) {
        m_simval rax;
        uint64_t out_ptr = 0x1000000000ull; /* smem dummy; check via t_sret24_rax + direct call */
        (void)out_ptr;
        if (lo.funcs[t_sret24.i]) CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[t_sret24.i], nullptr, 0, framed, &rax) && rax.v == 324);
    }
    /* Directly verify %rax == hidden_ptr on @sv_sret24 */
    if (lo.funcs[sv_sret24.i]) {
        for (int framed = 0; framed < 2; framed++) {
            m_func *run = lo.funcs[sv_sret24.i];
            if (framed) {
                m_alloc_out ao;
                l_frame_out fo;
                CHECK(m_alloc_spill(&m, run, M_ALLOC_CALLEE_SAVED_FIRST, &a, &ao) == G_OK && !ao.refused && ao.f2);
                CHECK(l_x64_frame(&m, ao.f2, &a, &fo) == G_OK && !fo.refused && fo.f3);
                run = fo.f3;
            }
            smem mm = {.next = SIM_FIRST};
            uint64_t dst = smem_new(&mm, 24, 8, 0xa5);
            uint64_t *symaddr = calloc(m.syms.len + 1, sizeof *symaddr);
            if (!symaddr) abort();
            sim h = {&g, &m, &lo, g.syms.len, g.syms.len + 1, g.syms.len + 2, symaddr, &mm, 0, false, false, false,
                     nullptr, framed != 0, nullptr, 0};
            stk_reset();
            uint64_t sp0 = STK_TOP - 8;
            m_simval p[T_NPREGS] = {0};
            p[T_RSP] = (m_simval){framed ? sp0 : 0x7ff0000, ~0ull, 0, 0};
            if (framed) CHECK(put_mark(&h, sp0, RET_MARK));
            p[T_RDI] = (m_simval){dst, ~0ull, 0, 0};
            p[T_RSI] = (m_simval){42, ~0ull, 0, 0};
            uint64_t steps = 0;
            m_simstop st = run_func(&h, run, p, &steps, 0);
            CHECK(st == M_SIM_RET && p[T_RAX].d == ~0ull && p[T_RAX].v == dst);
            free(symaddr);
            smem_free(&mm);
        }
    }

    /* Differential check vs g_run for odd-sized byval/sret, aliasing, 80B memcpy, and calli.c */
    g_runner rr;
    g_run_out ro;
    g_word rargs[1] = {{0, 0}}, rres[2] = {{0, 0}, {0, 0}};
    CHECK(g_run_init(&rr, &g) == G_OK);
    CHECK(g_run_call(&rr, t_alias, rargs, 1, rres, 2, nullptr, &ro) == G_OK && ro.end == G_RUN_RETURNED);
    g_run_free(&rr);
    for (int framed = 0; framed < 2; framed++) {
        m_simval rax;
        if (lo.funcs[t_alias.i]) {
            CHECK(ext_run(&g, &m, &lo, &a, lo.funcs[t_alias.i], nullptr, 0, framed, &rax));
            CHECK(rax.d == ~0ull && rax.v == rres[0].lo);
        }
    }

    /* Also run check_gmod over linear-scan + spill-all + framed on the pure-lowend funcs */
    if (lo.funcs[t_alias.i]) {
        m_alloc_out ao;
        l_frame_out fo;
        CHECK(m_verify_func(&m, lo.funcs[t_alias.i], false, nullptr, nullptr) == G_OK);
        CHECK(m_alloc_scan(&m, lo.funcs[t_alias.i], &a, &ao) == G_OK && !ao.refused && ao.f2);
        CHECK(m_check(&m, lo.funcs[t_alias.i], ao.f2, ao.origin, ao.param_loc, nullptr, nullptr) == G_OK);
        CHECK(l_x64_frame(&m, ao.f2, &a, &fo) == G_OK && !fo.refused && fo.f3);
        CHECK(m_verify_func(&m, fo.f3, true, nullptr, nullptr) == G_OK);
    }

    g_arena_free(&a);
    m_mod_free(&m);
    g_mod_free(&g);
}

/* A tail call is a jump: its stack arguments go over the area the function was entered with,
 * which holds as many places as the function's own stack arguments or results; one that needs
 * more is refused, one that fits is lowered. */
static void test_tail_room(void) {
#define A8 "%a: i64, %b: i64, %c: i64, %d: i64, %e: i64, %f: i64, %g: i64, %h: i64, $s"
#define P8 "%a, %a, %a, %a, %a, %a, %a, %a"
#define R8 "(i64, i64, i64, i64, i64, i64, i64, i64, st)"
    static const char text[] = "gir 1 ptrbits=64\n"
        "func @eight(" A8 ") -> (i64, st) {\n  return %h, $s\n}\n"
        "func @nine(%i: i64, " A8 ") -> (i64, st) {\n  return %i, $s\n}\n"
        "func @eight8(" A8 ") -> " R8 " {\n  return %a, %b, %c, %d, %e, %f, %g, %h, $s\n}\n"
        "func @small(%a: i64, $s) -> (i64, st) {\n  tailcall @eight(" P8 ", $s)\n}\n"
        "func @big(" A8 ") -> (i64, st) {\n  tailcall @eight(" P8 ", $s)\n}\n"
        "func @many(" A8 ") -> (i64, st) {\n  tailcall @nine(%a, " P8 ", $s)\n}\n"
        "func @res8(%a: i64, $s) -> " R8 " {\n  tailcall @eight8(" P8 ", $s)\n}\n";
#undef A8
#undef P8
#undef R8
    g_mod g;
    CHECK(g_parse_mod(&g, text, sizeof text - 1, nullptr) == G_OK);
    CHECK(g_verify(&g, nullptr, nullptr) == G_OK);
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    l_out lo;
    CHECK(lower_with(&g, &m, &a, &lo) == G_OK);
    static const char *const fits[] = {"eight", "nine", "eight8", "big", "res8"}, *const not[] = {"small", "many"};
    for (unsigned k = 0; k < 5; k++) {
        g_sym sy = {0};
        CHECK(g_mod_find_sym(&g, fits[k], strlen(fits[k]), &sy) == G_OK && lo.funcs[sy.i] != nullptr);
    }
    CHECK(lo.nrefused == 2);
    for (uint32_t k = 0; k < lo.nrefused; k++) {
        const char *nm = g_mod_sym(&g, (g_sym){lo.refused[k].sym})->name;
        CHECK((strcmp(nm, not[0]) == 0 || strcmp(nm, not[1]) == 0) && strcmp(lo.refused[k].why, L_WHY_TAIL_ROOM) == 0);
    }
    g_arena_free(&a);
    m_mod_free(&m);
    g_mod_free(&g);
}

/* Cold blocks of f. */
static uint32_t ncold(const m_func *f) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.len; b++) n += m_func_block(f, b)->cold;
    return n;
}

static char *read_file(const char *path, size_t *n);

static uint32_t get32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

/* What the distance at byte at of ms leads to; null when there is none. */
static const m_sym *far_sym(const m_mod *m, const m_sym *ms, uint32_t at) {
    for (uint32_t d = 0; d < ms->ndist; d++)
        if (ms->dist[d].at == at) return g_vec_at(&m->syms, ms->dist[d].to);
    return nullptr;
}

/* Reads trap record rec as a trap routine does: its code and exit value, and its text to s; false
 * when it is not made as l_common.h says. */
static bool read_record(const m_mod *m, uint32_t rec, uint32_t *code, int32_t *exit, g_sink *s) {
    const m_sym *ms = g_vec_at(&m->syms, rec), *why, *file, *fn;
    if (!ms->local || ms->nbytes != 16 || ms->align != 4) return false;
    why = far_sym(m, ms, 0), file = far_sym(m, ms, 4), fn = far_sym(m, ms, 12);
    if (!why || ms->ndist != 1u + (file != nullptr) + (fn != nullptr) || (fn && !file)) return false;
    if (why->nbytes < 12 || why->nbytes != 12 + get32(why->bytes + 8) || why->align != 4 || why->ndist) return false;
    *code = get32(why->bytes), *exit = (int32_t)get32(why->bytes + 4);
    g_putn(s, (const char *)why->bytes + 12, why->nbytes - 12);
    const m_sym *names[2] = {file, fn};
    for (unsigned k = 0; k < 2; k++) {
        const m_sym *n = names[k];
        if (!n) continue;
        if (n->nbytes < 4 || n->nbytes != 4 + get32(n->bytes) || n->align != 4 || n->ndist) return false;
        g_put(s, k ? " in " : " at ");
        g_putn(s, (const char *)n->bytes + 4, n->nbytes - 4);
        if (k == 0) g_put(s, ":"), g_put_u64(s, get32(ms->bytes + 8));
    }
    return true;
}

/* The records the trap routine gets, held to the exit values and texts tests/golden/traps.expect
 * writes by hand (cli_test holds `lowend run` to the same lines), lowered and framed; and the
 * sharing: one record and one cold block for each distinct (trap, place), cold blocks kept
 * through allocation and the frame. */
static void test_trap_records(void) {
    size_t n = 0, ne = 0;
    char *text = read_file("tests/golden/traps.gir", &n), *exp = read_file("tests/golden/traps.expect", &ne);
    CHECK(text != nullptr && exp != nullptr);
    if (!text || !exp) {
        free(text);
        free(exp);
        return;
    }
    g_mod g;
    CHECK(g_parse_mod(&g, text, n, nullptr) == G_OK && g_verify(&g, nullptr, nullptr) == G_OK);
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    l_out lo;
    g_sym fs = {0};
    CHECK(g_mod_find_sym(&g, "traps", 5, &fs) == G_OK);
    CHECK(lower_with(&g, &m, &a, &lo) == G_OK && lo.nrefused == 0 && lo.funcs[fs.i]);
    if (lo.funcs[fs.i]) {
        /* (7, t:10) twice, (7, t:11), (8, t:11), (7, u:10), (7, none), and div.s (two checks) and div.u at t:20 */
        uint32_t nrec = 0, nrest = 0;
        for (uint32_t k = g.syms.len; k < m.syms.len; k++) {
            const m_sym *ms = g_vec_at(&m.syms, k);
            if (ms->local) ms->ndist ? nrec++ : nrest++;
        }
        /* four reasons; the names t.low, u.low, traps and inner, once each */
        CHECK(nrest == 8);
        CHECK(nrec == 7 && ncold(lo.funcs[fs.i]) == 7);
        m_alloc_out ao;
        l_frame_out fo;
        CHECK(m_alloc_spill(&m, lo.funcs[fs.i], M_ALLOC_CALLEE_SAVED_FIRST, &a, &ao) == G_OK && ao.f2 && ncold(ao.f2) == 7);
        CHECK(ao.f2 && l_x64_frame(&m, ao.f2, &a, &fo) == G_OK && fo.f3 && ncold(fo.f3) == 7);
        unsigned lines = 0;
        for (char *line = strtok(exp, "\n"); line; line = strtok(nullptr, "\n")) {
            if (line[0] == '#' || !line[0]) continue;
            char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : nullptr;
            CHECK(t1 && t2);
            if (!t1 || !t2) continue;
            *t1 = *t2 = '\0';
            uint64_t in[2] = {0};
            char *end = line;
            in[0] = (uint64_t)strtoll(end, &end, 10);
            in[1] = (uint64_t)strtoll(end, &end, 10);
            int want_exit = atoi(t1 + 1);
            const char *want = t2 + 1;
            lines++;
            for (int framed = 0; framed < 2; framed++) {
                m_simval rax, rdi;
                m_simstop st = M_SIM_RET;
                (void)sim_ints(&g, &m, &lo, &a, lo.funcs[fs.i], in, 2, framed, &rax, &st, &rdi);
                bool ok = st == M_SIM_TRAP && rdi.v < m.syms.len;
                if (ok) {
                    g_memsink t;
                    g_memsink_init(&t, &a);
                    uint32_t code;
                    int32_t ex;
                    ok = read_record(&m, (uint32_t)rdi.v, &code, &ex, &t.sink) && ex == want_exit && t.len == strlen(want) &&
                         memcmp(t.data, want, t.len) == 0;
                }
                CHECK(ok);
                if (!ok) fprintf(stderr, "lower_test: @traps %s (%s): stop %d, rdi %llu: the record is not exit %d \"%s\"\n", line, framed ? "framed" : "lowered", (int)st, (unsigned long long)rdi.v, want_exit, want);
            }
        }
        CHECK(lines == 9);
    }
    g_arena_free(&a);
    m_mod_free(&m);
    g_mod_free(&g);
    free(text);
    free(exp);
    /* a message with a zero byte: the record holds every byte, as `lowend run` writes them (cli_test) */
    static const char zt[] = "gir 1 ptrbits=64\ntrap 7 \"a\\x00b\" exit=9\nfile 0 \"z.low\"\n\nfunc @f($0) -> (st) {\n  trap $0 code=7 !0:4\n}\n";
    static const char want[] = "trap 7: a\0b at z.low:4 in f";
    CHECK(g_parse_mod(&g, zt, sizeof zt - 1, nullptr) == G_OK);
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    g_arena_init(&a, 0);
    CHECK(lower_with(&g, &m, &a, &lo) == G_OK && lo.nrefused == 0);
    bool found = false;
    for (uint32_t k = g.syms.len; k < m.syms.len; k++) {
        const m_sym *ms = g_vec_at(&m.syms, k);
        if (!ms->local || !ms->ndist) continue;
        g_memsink t;
        g_memsink_init(&t, &a);
        uint32_t code = 0;
        int32_t ex = 0;
        found = read_record(&m, k, &code, &ex, &t.sink) && code == 7 && ex == 9 && t.len == sizeof want - 1 && memcmp(t.data, want, t.len) == 0;
    }
    CHECK(found);
    g_arena_free(&a);
    m_mod_free(&m);
    g_mod_free(&g);
}

/* ---- one module -------------------------------------------------------------------------------- */

/* The trap record of M-IR symbol rec says what g_run's end oa does: the trap's code (none for
 * a division), its exit value and g_trap_text's text. */
static bool record_agrees(const g_mod *g, const m_mod *m, uint64_t rec, const g_run_out *oa) {
    if (rec == NO_RECORD || rec >= m->syms.len) return false;
    uint32_t code = 0xffffffffu;
    int32_t exit = G_RUN_EXIT_NOCODE;
    if (oa->trap != G_NONE) {
        const g_trapinfo *ti = g_mod_trapinfo(g, (g_trap){oa->trap});
        code = ti->code, exit = ti->exit_value;
    }
    g_arena ta;
    g_arena_init(&ta, 0);
    g_memsink t, r;
    g_memsink_init(&t, &ta);
    g_memsink_init(&r, &ta);
    uint32_t rcode;
    int32_t rexit;
    g_trap_text(g, oa->trap, oa->node, &t.sink);
    bool ok = read_record(m, (uint32_t)rec, &rcode, &rexit, &r.sink) && rcode == code && rexit == exit && r.len == t.len &&
              memcmp(r.data, t.data, t.len) == 0;
    g_arena_free(&ta);
    return ok;
}

/* Whether register r holds float f of type t: its bits, defined, or any NaN for a NaN (G-IR
 * leaves a NaN's sign and payload open). */
static bool is_nan(g_ty t, uint64_t f) {
    return t == G_TY_F32 ? (f & 0x7fffffff) > 0x7f800000 : (f & ~(1ull << 63)) > 0x7ff0000000000000ull;
}
/* Whether register r holds lanes w of type t, each lane as same_float or bit for bit. */
static bool same_lanes(g_ty t, m_simval r, g_word w) {
    if (r.d != ~0ull || r.dh != ~0ull) return false;
    g_ty e = g_ty_elem(t);
    if (!g_ty_is_float(e)) return r.v == w.lo && r.vh == w.hi;
    unsigned n = e == G_TY_F32 ? 32 : 64;
    for (unsigned k = 0; k < 128 / n; k++) {
        uint64_t a = (k * n < 64 ? r.v : r.vh) >> (k * n % 64), b = (k * n < 64 ? w.lo : w.hi) >> (k * n % 64);
        if (n == 32) a &= 0xffffffff, b &= 0xffffffff;
        if (a != b && !(is_nan(e, a) && is_nan(e, b))) return false;
    }
    return true;
}
static bool same_float(g_ty t, m_simval r, uint64_t f) {
    uint64_t m = t == G_TY_F32 ? 0xffffffffull : ~0ull;
    if ((r.d & m) != m) return false;
    return (r.v & m) == f || (is_nan(t, r.v & m) && is_nan(t, f));
}

static bool same_out(const g_run_out *a, const g_word *ra, const g_run_out *b, const g_word *rb, uint32_t nres) {
    if (a->end != b->end) return false;
    if (a->end == G_RUN_TRAPPED) return a->trap == b->trap;
    for (uint32_t k = 0; k < nres; k++)
        if (ra[k].lo != rb[k].lo || ra[k].hi != rb[k].hi) return false;
    return true;
}

/* The bytes a run may leave behind: every data symbol and every argument buffer. */
#define BUF_SIZE 64

typedef struct {
    g_runner r;
    g_word bufs[16];
    bool ok;
} side;

static bool side_init(side *x, const g_mod *g, uint64_t first, const uint32_t *ptr_params, unsigned nptr) {
    x->ok = (first ? g_run_init_at(&x->r, g, first) : g_run_init(&x->r, g)) == G_OK;
    for (unsigned k = 0; k < nptr && x->ok; k++) {
        unsigned char *b;
        x->ok = g_run_alloc(&x->r, BUF_SIZE, 16, &x->bufs[k]) == G_OK && g_run_bytes(&x->r, x->bufs[k], BUF_SIZE, &b) == G_OK;
        if (x->ok)
            for (unsigned i = 0; i < BUF_SIZE; i++) b[i] = (unsigned char)(i * 13 + ptr_params[k] * 7 + 1);
    }
    return x->ok;
}

/* The bytes of object o (data symbol o, or buffer o - nsyms) of a runner; nullptr if none. */
static unsigned char *side_bytes(side *x, const g_mod *g, uint32_t o, uint64_t *n) {
    unsigned char *b = nullptr;
    g_word w;
    if (o < g->syms.len) {
        const g_syminfo *si = g_mod_sym(g, (g_sym){o});
        if (si->kind != G_SK_DATA || si->nbytes == 0 || g_run_symaddr(&x->r, (g_sym){o}, &w) != G_OK) return nullptr;
        *n = si->nbytes;
    } else {
        w = x->bufs[o - g->syms.len];
        *n = BUF_SIZE;
    }
    return g_run_bytes(&x->r, w, *n, &b) == G_OK ? b : nullptr;
}

/* The number of cases compared. */
/* allocated: the framed functions of the spill-everything allocator, scanned: of linear scan;
 * either may be null (that run left out). */
static unsigned check_func(const g_mod *g, m_mod *m, l_out *lo, m_func **allocated, m_func **scanned, uint32_t s) {
    const g_syminfo *si = g_mod_sym(g, (g_sym){s});
    const g_ftypeinfo *ft = g_mod_ftypeinfo(g, (g_ftype){si->ftype});
    const m_func *f = lo->funcs[s];
    const uint64_t *lists[16];
    unsigned lens[16], nptr = 0;
    uint32_t np = ft->nparams, nres = ft->nres, ptr_params[16];
    unsigned compared = 0;
    if (np > 16 || nres > 16) {
        T.not_run++;
        return 0;
    }
    uint64_t full = 1;
    static const uint64_t one_buffer[] = {0};
    for (uint32_t k = 0; k < np; k++) {
        g_ty t = g_mod_ftype_param(g, ft, k);
        if (t == G_TY_ST) {
            lists[k] = nullptr;
            lens[k] = 1;
            continue;
        }
        if (t == G_TY_PTR) { /* a buffer of its own */
            ptr_params[nptr++] = k;
            lists[k] = one_buffer;
            lens[k] = 1;
            continue;
        }
        lists[k] = vals_of(t, k, &lens[k]);
        if (!lists[k]) { /* no values for this type */
            T.not_run++;
            return 0;
        }
        if (full < (1ull << 40)) full *= lens[k];
    }
    uint32_t nobj = g->syms.len + nptr;
    /* 64 cases, or 256 with an i128 argument: every pair of two i128 values runs */
    bool wide_args = false;
    for (uint32_t k = 0; k < np; k++) wide_args |= two_words(g_mod_ftype_param(g, ft, k));
    bool lane_args = false; /* every pair of bytes in some lane: 4096 cases */
    for (uint32_t k = 0; k < np; k++) lane_args |= g_ty_is_lane(g_mod_ftype_param(g, ft, k));
    unsigned cap = lane_args && np == 2 ? LANE_CASES : wide_args ? 256 : 64;
    unsigned total = full > cap ? cap : (unsigned)full;
    for (unsigned c = 0; c < total; c++) {
        /* fresh memory on all sides for each case */
        side A, B;
        bool ready_a = side_init(&A, g, 0, ptr_params, nptr); /* both, so both can be freed */
        bool ready_b = side_init(&B, g, 1ull << 40, ptr_params, nptr);
        bool ready = ready_a && ready_b;
        unsigned char bufinit[16][BUF_SIZE]; /* the argument buffers as the run starts */
        for (unsigned k = 0; k < nptr; k++) {
            uint64_t n = 0;
            unsigned char *b = ready ? side_bytes(&A, g, g->syms.len + k, &n) : nullptr;
            if (b) memcpy(bufinit[k], b, BUF_SIZE);
            else memset(bufinit[k], 0, BUF_SIZE);
        }
        g_word args_a[16], args_b[16], res_a[16], res_b[16];
        uint64_t vals[16], valh[16];
        /* all combinations, or the cap spread over them */
        uint64_t rest = full > cap ? (c * 2654435761ull) % full : c;
        unsigned kp = 0;
        for (uint32_t k = 0; k < np; k++) {
            bool w = two_words(g_mod_ftype_param(g, ft, k));
            uint64_t val = lists[k] ? lists[k][(w ? 2 : 1) * (rest % lens[k])] : 0;
            uint64_t vh = w ? lists[k][2 * (rest % lens[k]) + 1] : 0;
            rest /= lens[k];
            vals[k] = val;
            valh[k] = vh;
            args_a[k] = args_b[k] = (g_word){val, vh};
            if (lists[k] == one_buffer) {
                args_a[k] = A.bufs[kp];
                args_b[k] = B.bufs[kp];
                kp++;
            }
        }
        T.cases++;
        g_run_limits lim = {1000000, 500, 0};
        g_run_out oa = {0}, ob = {0};
        int verdict = 0; /* 0 compared, 1 skipped, 2 address-dependent, 3 callee refused, 4 too deep */
        if (!ready || g_run_call(&A.r, (g_sym){s}, args_a, np, res_a, nres, &lim, &oa) != G_OK ||
            g_run_call(&B.r, (g_sym){s}, args_b, np, res_b, nres, &lim, &ob) != G_OK ||
            (oa.end != G_RUN_RETURNED && oa.end != G_RUN_TRAPPED))
            verdict = 1;
        else if (!same_out(&oa, res_a, &ob, res_b, nres))
            verdict = 2;
        for (uint32_t o = 0; o < nobj && verdict == 0; o++) { /* memory the two layouts disagree on */
            uint64_t n1 = 0, n2 = 0;
            unsigned char *b1 = side_bytes(&A, g, o, &n1), *b2 = side_bytes(&B, g, o, &n2);
            if (b1 && b2 && memcmp(b1, b2, n1) != 0) verdict = 2;
        }
        /* the simulator, before allocation and after it (when the function was allocated) */
        bool agree = true;
        int failed_mode = -1;
        m_simstop st = M_SIM_NEXT;
        m_simval p[T_NPREGS] = {0};
        const char *mem_why = nullptr, *frame_why = nullptr;
        for (int mode = 0; mode < 3 && verdict == 0 && agree; mode++) {
            m_func **set = mode == 1 ? allocated : mode == 2 ? scanned : nullptr;
            const m_func *run = mode ? (set ? set[s] : nullptr) : f;
            if (!run) {
                if (mode == 0) break;
                continue;
            }
            smem mm = {.next = SIM_FIRST};
            uint64_t *symaddr = calloc(m->syms.len + 1, sizeof *symaddr), simbuf[16];
            if (!symaddr) abort();
            for (uint32_t k = 0; k < m->syms.len; k++) {
                const g_syminfo *ki = k < g->syms.len ? g_mod_sym(g, (g_sym){k}) : nullptr;
                if (ki && ki->kind == G_SK_DATA) {
                    symaddr[k] = smem_new(&mm, ki->nbytes, ki->align, 0);
                    if (ki->nbytes) memcpy(smem_find(&mm, symaddr[k], 1)->bytes, ki->bytes, ki->nbytes);
                } else {
                    symaddr[k] = (1ull << 45) + 16ull * k; /* code: no bytes to touch */
                }
            }
            for (unsigned k = 0; k < nptr; k++) {
                simbuf[k] = smem_new(&mm, BUF_SIZE, 16, 0);
                memcpy(smem_find(&mm, simbuf[k], 1)->bytes, bufinit[k], BUF_SIZE);
            }
            memset(p, 0, sizeof p);
            p[T_RSP] = (m_simval){0x7ff0000, ~0ull, 0, 0};
            m_simval entry[T_NPREGS] = {0};
            sim h = {g, m, lo, g->syms.len, g->syms.len + 1, g->syms.len + 2, symaddr, &mm, 0, false, false, false,
                     set, mode != 0, nullptr, 0};
            /* the arguments past the registers go on the stack, at a 16-aligned top S, 8 bytes each;
             * with frames the function is entered as if called, rsp = S - 8 at the return address */
            uint32_t nstk = 0, ni_ = 0, nfl = 0, nrs = 0, nri = 0, nrf = 0;
            for (uint32_t k = 0; k < nres; k++) { /* results past the registers come back in the same area */
                g_ty rt = g_mod_ftype_result(g, ft, k);
                unsigned nh = two_words(rt) ? 2 : 1;
                if (rt == G_TY_ST) continue;
                if (in_xmm(rt) ? nrf++ >= 4 : nri + nh > 6) nrs += nh;
                else if (!in_xmm(rt)) nri += nh;
            }
            for (uint32_t k = 0; k < np; k++) {
                if (!lists[k]) continue;
                g_ty pt = g_mod_ftype_param(g, ft, k);
                if (pt == G_TY_I128) { /* two registers or two places, never one of each */
                    if (ni_ + 2 <= 6) ni_ += 2;
                    else nstk += 2;
                    continue;
                }
                bool fl = in_xmm(pt);
                if (fl ? nfl++ >= 8 : ni_++ >= 6) nstk += two_words(pt) ? 2 : 1;
            }
            if (nrs > nstk) nstk = nrs;
            uint64_t top_args = (STK_TOP - 64 - 8ull * nstk) & ~15ull, sp0 = top_args - 8;
            stk_reset();
            if (mode) { /* as if called: the return address at rsp, callee-saved registers holding the caller's */
                CHECK(put_mark(&h, sp0, RET_MARK));
                p[T_RSP] = (m_simval){sp0, ~0ull, 0, 0};
                for (unsigned k = 0; k < NCS; k++) p[callee_saved[k]] = (m_simval){0x0c5e000000000000ull + 0x1111ull * (k + 1), ~0ull, 0, 0};
            }
            unsigned na = 0, nf = 0, ns = 0;
            kp = 0;
            for (uint32_t k = 0; k < np; k++) {
                if (!lists[k]) continue;
                uint64_t val = lists[k] == one_buffer ? simbuf[kp++] : vals[k];
                g_ty pt = g_mod_ftype_param(g, ft, k);
                if (pt == G_TY_I128) {
                    if (na + 2 <= 6) {
                        p[argregs[na++]] = (m_simval){val, ~0ull, 0, 0};
                        p[argregs[na++]] = (m_simval){valh[k], ~0ull, 0, 0};
                    } else {
                        CHECK(put_mark(&h, top_args + 8ull * ns++, val));
                        CHECK(put_mark(&h, top_args + 8ull * ns++, valh[k]));
                    }
                } else if (g_ty_is_lane(pt)) {
                    if (nf < 8) p[T_XMM0 + nf++] = (m_simval){val, ~0ull, valh[k], ~0ull};
                    else {
                        CHECK(put_mark(&h, top_args + 8ull * ns++, val));
                        CHECK(put_mark(&h, top_args + 8ull * ns++, valh[k]));
                    }
                } else if (g_ty_is_float(pt) && nf < 8) /* an f32's register: nothing defined above it */
                    p[T_XMM0 + nf++] = (m_simval){val | (pt == G_TY_F32 ? 0x5a5a5a5a00000000ull : 0), pt == G_TY_F32 ? 0xffffffffull : ~0ull, 0, 0};
                else if (!g_ty_is_float(pt) && na < 6) p[argregs[na++]] = (m_simval){val, ~0ull, 0, 0};
                else CHECK(put_mark(&h, top_args + 8ull * ns++, val));
            }
            memcpy(entry, p, sizeof entry);
            uint64_t steps = 0;
            st = run_func(&h, run, p, &steps, top_args);
            if (st == M_SIM_RET && mode && !came_back(&h, p, entry, sp0)) st = M_SIM_MEMORY;
            if (h.callee_refused) verdict = 3;
            else if (h.too_deep && !h.frame_why) verdict = 4;
            if (verdict == 0) {
                if (oa.end == G_RUN_TRAPPED) {
                    /* the trap routine gets the record g_run's trap and place make */
                    agree = st == M_SIM_TRAP && record_agrees(g, m, p[T_RDI].v, &oa);
                } else {
                    agree = st == M_SIM_RET;
                    uint32_t nr = 0, nfr = 0, nm = 0;
                    for (uint32_t k = 0; k < nres && agree; k++) {
                        g_ty rt = g_mod_ftype_result(g, ft, k);
                        if (rt == G_TY_ST) continue;
                        unsigned nh = two_words(rt) ? 2 : 1;
                        m_simval got[2];
                        bool fl = in_xmm(rt), in_reg = fl ? nfr < 4 : nr + nh <= 6;
                        if (in_reg) {
                            for (unsigned h2 = 0; h2 < (fl ? 1 : nh); h2++) got[h2] = fl ? p[T_XMM0 + nfr++] : p[resregs[nr++]];
                        } else { /* past the registers: 8 bytes each above the return address */
                            for (unsigned h2 = 0; h2 < nh; h2++) {
                                unsigned char *d = nullptr, *b = mem_at(&h, top_args + 8ull * nm++, 8, &d);
                                got[h2] = (m_simval){0, 0, 0, 0};
                                for (unsigned q = 0; b && d && q < 8; q++) {
                                    got[h2].v |= (uint64_t)b[q] << (8 * q);
                                    got[h2].d |= (uint64_t)d[q] << (8 * q);
                                }
                            }
                            if (fl && rt == G_TY_F32) got[0].d |= ~0xffffffffull; /* 4 bytes written */
                        }
                        if (fl && nh == 2) {
                            if (!in_reg) got[0].vh = got[1].v, got[0].dh = got[1].d;
                            agree = same_lanes(rt, got[0], res_a[k]);
                        } else if (fl) agree = same_float(rt, got[0], res_a[k].lo);
                        else if (nh == 2) agree = got[0].d == ~0ull && got[1].d == ~0ull && got[0].v == res_a[k].lo && got[1].v == res_a[k].hi;
                        else agree = got[0].d == ~0ull && got[0].v == res_a[k].lo;
                    }
                }
                for (uint32_t o = 0; o < nobj && agree; o++) { /* and the same bytes left behind */
                    uint64_t n = 0;
                    unsigned char *b1 = side_bytes(&A, g, o, &n);
                    mobj *so = o < g->syms.len ? (b1 ? smem_find(&mm, symaddr[o], 1) : nullptr) : smem_find(&mm, simbuf[o - g->syms.len], 1);
                    bool undef = false; /* a byte left with bits never written (a store too wide for its value) */
                    for (uint64_t k = 0; so && b1 && k < n && !undef; k++) undef = so->def[k] != 0xff;
                    if (b1 && so && (memcmp(b1, so->bytes, n) != 0 || undef)) {
                        agree = false;
                        mem_why = o < g->syms.len ? g_mod_sym(g, (g_sym){o})->name : "an argument buffer";
                    }
                }
                if (!agree) failed_mode = mode;
                if (!agree && h.frame_why) frame_why = h.frame_why;
                if (mode == 1) T.compared_after++;
                if (mode == 2) T.compared_scan++;
                if (mode && agree && h.tails > 1000) T.long_tails++; /* only jumps get that far */
            }
            smem_free(&mm);
            free(symaddr);
        }
        if (A.ok) g_run_free(&A.r);
        if (B.ok) g_run_free(&B.r);
        switch (verdict) {
        case 1: T.skipped++; continue;
        case 2: T.addr_dep++; continue;
        case 3: T.callee_refused++; continue;
        case 4: T.too_deep++; continue;
        default: break;
        }
        T.compared++;
        compared++;
        CHECK(agree);
        if (!agree) {
            fprintf(stderr, "lower_test: @%s case %u (%s allocation): g_run %s", si->name, c, failed_mode == 2 ? "linear-scan" : failed_mode ? "spill-everything" : "before",
                    oa.end == G_RUN_TRAPPED ? "traps" : "returns");
            if (oa.end == G_RUN_RETURNED)
                for (uint32_t k = 0; k < nres; k++) fprintf(stderr, " %#llx", (unsigned long long)res_a[k].lo);
            else fprintf(stderr, " %u", oa.trap);
            fprintf(stderr, ", the simulator stops %d with rax %#llx (defined %#llx), xmm0 %#llx (defined %#llx)", (int)st,
                    (unsigned long long)p[T_RAX].v, (unsigned long long)p[T_RAX].d, (unsigned long long)p[T_XMM0].v,
                    (unsigned long long)p[T_XMM0].d);
            if (mem_why) fprintf(stderr, ", and the bytes of %s differ", mem_why);
            if (frame_why) fprintf(stderr, ", and %s", frame_why);
            fprintf(stderr, "; args");
            for (uint32_t k = 0; k < np; k++) fprintf(stderr, " %#llx", (unsigned long long)args_a[k].lo);
            fprintf(stderr, "\n");
            return compared;
        }
    }
    return compared;
}

/* ---- allocations broken one step (the sweep) -------------------------------------------------- */

static uint64_t brk_rng;
static uint32_t brk_below(uint32_t n) {
    brk_rng = brk_rng * 6364136223846793005ull + 1442695040888963407ull;
    return n ? (uint32_t)((brk_rng >> 33) % n) : 0;
}

typedef struct {
    int kind;          /* 0 none, 1 an inserted instruction dropped, 2 a register operand changed */
    uint32_t block, inst, prev, opnd;
    m_opnd saved;
} brk;

/* Breaks f2 one step: drops an inserted instruction, or moves one register operand to another
 * free register. Undone by unbreak. */
static brk break_once(m_func *f2, const uint32_t *origin) {
    brk b = {0};
    static const unsigned pool[] = {T_RAX, T_RCX, T_RDX, T_RSI, T_RDI, T_R8, T_R9, T_R10};
    for (int tries = 0; tries < 20 && b.kind == 0; tries++) {
        uint32_t i = brk_below(f2->insts.len);
        uint32_t blk = M_NONE, prev = M_NONE;
        for (uint32_t k = 0; k < f2->blocks.len && blk == M_NONE; k++) {
            uint32_t pv = M_NONE;
            for (uint32_t j = m_func_block(f2, k)->first; j != M_NONE; pv = j, j = m_func_inst(f2, j)->next)
                if (j == i) {
                    blk = k;
                    prev = pv;
                    break;
                }
        }
        if (blk == M_NONE) continue;
        if (brk_below(2) == 0 && origin[i] == M_NONE) {
            m_block *bk = m_func_block(f2, blk);
            if (prev == M_NONE) bk->first = m_func_inst(f2, i)->next;
            else m_func_inst(f2, prev)->next = m_func_inst(f2, i)->next;
            if (bk->last == i) bk->last = prev;
            bk->ninsts--;
            b = (brk){1, blk, i, prev, 0, {0}};
        } else {
            const m_inst *in = m_func_inst(f2, i);
            if (in->nops == 0) continue;
            uint32_t k = brk_below(in->nops);
            m_opnd *o = m_func_opnd(f2, in->ops + k);
            if (o->kind != M_OK_REG || !o->phys) continue;
            b = (brk){2, blk, i, prev, in->ops + k, *o};
            unsigned at = brk_below(8);
            if (pool[at] == o->reg) at = (at + 1 + brk_below(7)) % 8;
            unsigned r = pool[at];
            o->reg = r;
            o->fixed = (uint8_t)r;
        }
    }
    return b;
}

static void unbreak(m_func *f2, const brk *b) {
    if (b->kind == 1) {
        m_block *bk = m_func_block(f2, b->block);
        if (b->prev == M_NONE) bk->first = b->inst;
        else m_func_inst(f2, b->prev)->next = b->inst;
        if (bk->last == b->prev) bk->last = b->inst;
        bk->ninsts++;
    } else if (b->kind == 2) {
        *m_func_opnd(f2, b->opnd) = b->saved;
    }
}

/* strict: every function is lowered and has at least one case compared. */
/* ---- frames ---------------------------------------------------------------------------------- */

/* What the unwinder would know at a point, from the notes; and what is true, from the code. */
typedef struct {
    unsigned cfa_reg;
    int64_t cfa_off;
    bool has[T_NPREGS];
    int64_t at[T_NPREGS]; /* saved at frame address + at */
} cfi_state;

typedef struct {
    bool sp_ok, bp_ok;
    int64_t sp, bp;          /* frame address - rsp, frame address - rbp */
    bool saved[T_NPREGS];    /* the caller's value is kept at frame address + save */
    int64_t save[T_NPREGS];
    bool caller[T_NPREGS];   /* the register still holds the caller's value */
} real_state;

static bool cs_reg(unsigned r) {
    for (unsigned k = 0; k < NCS; k++)
        if (callee_saved[k] == r) return true;
    return false;
}

/* What a note says against what is so, before an instruction that may stop: the frame
 * address rule evaluates to the frame address, every register no longer holding the caller's
 * value has a note, and every note names a place that really holds it. */
static const char *cfi_agrees(const cfi_state *n, const real_state *r) {
    if (n->cfa_reg == T_RSP && !(r->sp_ok && r->sp == n->cfa_off)) return "the frame address rule (rsp) is wrong here";
    if (n->cfa_reg == T_RBP && !(r->bp_ok && r->bp == n->cfa_off)) return "the frame address rule (rbp) is wrong here";
    if (n->cfa_reg != T_RSP && n->cfa_reg != T_RBP) return "the frame address rule names another register";
    for (unsigned q = 0; q < T_NPREGS; q++) {
        if (!cs_reg(q)) continue;
        if (!r->caller[q] && !n->has[q]) return "a callee-saved register was changed with no note of where it is kept";
        if (n->has[q] && !(r->saved[q] && r->save[q] == n->at[q])) return "a note names a place that does not hold the register";
    }
    return nullptr;
}

static int64_t mem_disp(const m_func *f, const m_opnd *o, unsigned *base) {
    const m_mem *mm = m_func_mem(f, o->reg);
    *base = mm->index == M_NONE && mm->sym == M_NONE && mm->slot == M_NONE ? mm->base : M_NONE;
    return mm->disp;
}

static const char *cfi_walk(const m_mod *m, const m_target *t, const m_func *f, const uint32_t *order, cfi_state *np,
                            cfi_state *keptp, real_state *rp, real_state *bodyp, bool *have_bodyp, bool *rememberedp,
                            uint32_t *at_block, uint32_t *at_inst);

/* Follows f3's code in block order, as it is written out, with the notes; nullptr when they
 * agree before every instruction. */
static const char *cfi_check(const m_mod *m, const m_func *f, uint32_t *at_block, uint32_t *at_inst) {
    const m_target *t = m->target;
    cfi_state n = {.cfa_reg = T_RSP, .cfa_off = 8}, kept = n;
    real_state r = {.sp_ok = true, .sp = 8}, body = {0};
    bool have_body = false, remembered = false;
    for (unsigned q = 0; q < T_NPREGS; q++) r.caller[q] = true;
    uint32_t *order = malloc((f->blocks.len + 1) * sizeof *order);
    if (!order) abort();
    l_block_order(f, order); /* as l_asm writes them: the cold blocks last */
    const char *res = cfi_walk(m, t, f, order, &n, &kept, &r, &body, &have_body, &remembered, at_block, at_inst);
    free(order);
    return res;
}

static const char *cfi_walk(const m_mod *m, const m_target *t, const m_func *f, const uint32_t *order, cfi_state *np,
                            cfi_state *keptp, real_state *rp, real_state *bodyp, bool *have_bodyp, bool *rememberedp,
                            uint32_t *at_block, uint32_t *at_inst) {
    (void)m;
    cfi_state n = *np, kept = *keptp;
    real_state r = *rp, body = *bodyp;
    bool have_body = *have_bodyp, remembered = *rememberedp;
    if (order[0] != f->entry) return "the entry block is not written first";
    const cfi_state n0 = n;
    const real_state r0 = r;
    cfi_state body_n = n;
    uint32_t nbare = 0;
    for (uint32_t b = 0; b < f->blocks.len; b++) nbare += m_func_block(f, b)->bare;
    /* with bare blocks (l_late.h) those first: some of them make the frame the others start with,
     * and the writer says the notes anew where the two kinds meet */
    for (uint32_t ob = 0; ob < (nbare ? 2 : 1) * f->blocks.len; ob++) {
        uint32_t b = order[ob % f->blocks.len];
        const m_block *bk = m_func_block(f, b);
        if (nbare && bk->bare != (ob < f->blocks.len)) continue;
        if (bk->bare) {
            n = n0, r = r0;
        } else if (nbare || b != f->entry) {
            if (!have_body) return "a block is written before any jump fixes the body's state";
            r = body;
            if (nbare) n = body_n;
        }
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            *at_block = b;
            *at_inst = i;
            if (in->op == M_OP_CFI) {
                int64_t p = in->nops > 0 ? m_func_opnd(f, in->ops)->imm : 0, q = in->nops > 1 ? m_func_opnd(f, in->ops + 1)->imm : 0;
                switch (in->cc) {
                case M_CFI_DEF_CFA: n.cfa_reg = (unsigned)p, n.cfa_off = q; break;
                case M_CFI_DEF_CFA_OFFSET: n.cfa_off = p; break;
                case M_CFI_DEF_CFA_REGISTER: n.cfa_reg = (unsigned)p; break;
                case M_CFI_OFFSET:
                    if (p >= 0 && p < T_NPREGS) n.has[p] = true, n.at[p] = q;
                    break;
                case M_CFI_REMEMBER: kept = n, remembered = true; break;
                default: return "a note of no kind";
                }
                continue;
            }
            if (in->op == M_OP_ARGS) continue;
            const char *why = cfi_agrees(&n, &r);
            if (why) return why;
            const m_instdesc *d = m_desc(t, in->op);
            if (!d) return "an op with no row";
            if (d->flags & (M_IF_JUMP | M_IF_COND)) { /* the state every other block starts from */
                const bool is_bare = nbare && r.sp_ok && r.sp == 8;
                if (nbare && m_func_block(f, m_func_opnd(f, in->ops)->reg)->bare != is_bare)
                    return is_bare ? "a jump without a frame to a block that has one" : "a jump with a frame to a block without";
                if (is_bare) continue;
                if (have_body && (r.sp_ok != body.sp_ok || r.sp != body.sp || r.bp_ok != body.bp_ok || r.bp != body.bp))
                    return "two jumps leave different frames";
                if (!have_body) body = r, body_n = n, have_body = true;
            }
            const m_opnd *o0 = in->nops > 0 ? m_func_opnd(f, in->ops) : nullptr;
            const m_opnd *o1 = in->nops > 1 ? m_func_opnd(f, in->ops + 1) : nullptr;
            unsigned mb = M_NONE;
            if (in->op == T_X64_PUSH) {
                r.sp += 8;
                if (o0 && o0->kind == M_OK_REG && o0->phys && r.caller[o0->reg] && cs_reg(o0->reg) && r.sp_ok && !r.saved[o0->reg])
                    r.saved[o0->reg] = true, r.save[o0->reg] = -r.sp;
                continue;
            }
            if (in->op == T_X64_POP) {
                r.sp -= 8;
                if (o0 && o0->kind == M_OK_REG && o0->phys) {
                    unsigned q = o0->reg;
                    r.caller[q] = r.saved[q] && r.sp_ok && r.save[q] == -(r.sp + 8);
                    if (q == T_RBP) r.bp_ok = false;
                    if (q == T_RSP) r.sp_ok = false;
                }
                continue;
            }
            if (in->op == T_X64_MOV && in->width == 8 && o0 && o1) {
                if (o0->kind == M_OK_REG && o0->phys && o1->kind == M_OK_REG && o1->phys) {
                    if (o0->reg == T_RBP && o1->reg == T_RSP) {
                        r.bp_ok = r.sp_ok, r.bp = r.sp, r.caller[T_RBP] = false;
                        continue;
                    }
                    if (o0->reg == T_RSP && o1->reg == T_RBP) {
                        r.sp_ok = r.bp_ok, r.sp = r.bp;
                        continue;
                    }
                }
                if (o0->kind == M_OK_MEM && o1->kind == M_OK_REG && o1->phys) { /* a save */
                    int64_t dd = mem_disp(f, o0, &mb);
                    /* the first copy of the caller's value is its save; later copies are other stores */
                    if (mb == T_RBP && r.bp_ok && r.caller[o1->reg] && cs_reg(o1->reg) && !r.saved[o1->reg])
                        r.saved[o1->reg] = true, r.save[o1->reg] = dd - r.bp;
                    continue;
                }
                if (o0->kind == M_OK_REG && o0->phys && o1->kind == M_OK_MEM) { /* maybe a restore */
                    int64_t dd = mem_disp(f, o1, &mb);
                    unsigned q = o0->reg;
                    r.caller[q] = mb == T_RBP && r.bp_ok && r.saved[q] && r.save[q] == dd - r.bp;
                    if (q == T_RBP) r.bp_ok = false;
                    if (q == T_RSP) r.sp_ok = false;
                    continue;
                }
            }
            if ((in->op == T_X64_SUB || in->op == T_X64_ADD) && o0 && o0->kind == M_OK_REG && o0->phys && o0->reg == T_RSP) {
                const m_opnd *o2 = in->nops > 2 ? m_func_opnd(f, in->ops + 2) : nullptr;
                if (o2 && o2->kind == M_OK_IMM) r.sp += in->op == T_X64_SUB ? o2->imm : -o2->imm;
                else r.sp_ok = false;
                continue;
            }
            /* anything else: its register defs */
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind != M_OK_REG || !o->phys || o->role != M_DEF || o->reg >= T_NPREGS) continue;
                r.caller[o->reg] = false;
                if (o->reg == T_RSP) r.sp_ok = false;
                if (o->reg == T_RBP) r.bp_ok = false;
            }
            if (d->flags & M_IF_TERM) {
                if (remembered) n = kept, remembered = false;
            }
        }
    }
    return nullptr;
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* The distinct source locations of f's instructions, sorted. */
static uint32_t *locs_of(const m_func *f, uint32_t *n) {
    uint32_t *l = malloc((f->insts.len + 1) * sizeof *l), k = 0;
    if (!l) abort();
    for (uint32_t i = 0; i < f->insts.len; i++)
        if (m_func_inst(f, i)->loc != M_NONE) l[k++] = m_func_inst(f, i)->loc;
    qsort(l, k, sizeof *l, cmp_u32);
    uint32_t u = 0;
    for (uint32_t i = 0; i < k; i++)
        if (u == 0 || l[u - 1] != l[i]) l[u++] = l[i];
    *n = u;
    return l;
}

static int cmp_iv(const void *a, const void *b) {
    const int64_t *x = a, *y = b;
    return x[0] < y[0] ? -1 : x[0] > y[0];
}

/* Frames f2: no refusal, the verifier takes it as allocated, and its notes agree. */
/* The layout, held to what l_layout.h says of it, by a walk of its own: the blocks written are
 * those the entry reaches, each once, the entry first, no cold one before one that is not; no
 * branch goes to a block that only jumps on elsewhere, and none to the next block where its
 * opposite would let the jump after it go. */
static const char *layout_check(const m_func *f, const l_layout *l) {
    uint32_t nb = f->blocks.len, n = 0, sp = 0;
    uint8_t *reach = calloc(nb + 1, 1), *put = calloc(nb + 1, 1);
    uint32_t *stack = malloc((nb + 1) * sizeof *stack);
    if (!reach || !put || !stack) abort();
    const char *why = l->n == 0 || l->order[0] != f->entry ? "the entry is not first" : nullptr;
    reach[f->entry] = 1, stack[sp++] = f->entry, n = 1;
    while (sp && !why) {
        uint32_t b = stack[--sp];
        for (uint32_t i = m_func_block(f, b)->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind != M_OK_BLOCK) continue;
                const m_block *t = m_func_block(f, o->reg);
                if (t->ninsts == 1 && m_func_inst(f, t->first)->op == T_X64_JMP) { /* only a ring of such may stay */
                    uint32_t at = o->reg, steps = 0;
                    while (steps++ <= nb && m_func_block(f, at)->ninsts == 1 && m_func_inst(f, m_func_block(f, at)->first)->op == T_X64_JMP)
                        at = m_func_opnd(f, m_func_inst(f, m_func_block(f, at)->first)->ops)->reg;
                    if (steps <= nb) why = "a branch to a block that only jumps on";
                }
                if (!reach[o->reg]) reach[o->reg] = 1, stack[sp++] = o->reg, n++;
            }
        }
    }
    bool cold = false;
    for (uint32_t k = 0; k < l->n && !why; k++) {
        uint32_t b = l->order[k];
        if (b >= nb || put[b] || !reach[b]) {
            why = "a block written twice, or one nothing reaches";
            break;
        }
        put[b] = 1;
        if (cold && !m_func_block(f, b)->cold) why = "a cold block before one that is not";
        cold |= m_func_block(f, b)->cold && b != f->entry;
        for (uint32_t i = m_func_block(f, b)->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            if (in->op == T_X64_JCC && k + 1 < l->n && m_func_opnd(f, in->ops)->reg == l->order[k + 1] &&
                m_func_opnd(f, m_func_inst(f, in->next)->ops)->reg != l->order[k + 1])
                why = "a branch over a jump to the next block";
        }
    }
    if (!why && l->n != n) why = "a block the entry reaches is not written";
    free(reach);
    free(put);
    free(stack);
    return why;
}

/* f as it is written: a copy with only the blocks of the layout, numbered by their place, so
 * that the verifier can be asked about every rule (blocks jumped past would break REACH). */
static m_func written_as(const m_func *f, const l_layout *l, g_arena *a) {
    m_func w = *f;
    void *p = nullptr, *q = nullptr, *r = nullptr;
    if (g_arena_alloc(a, l->n * sizeof(m_block), alignof(m_block), &p) != G_OK ||
        g_arena_alloc(a, (f->opnds.len + 1) * sizeof(m_opnd), alignof(m_opnd), &q) != G_OK ||
        g_arena_alloc(a, (f->blocks.len + 1) * sizeof(uint32_t), alignof(uint32_t), &r) != G_OK)
        abort();
    m_block *bs = p;
    uint32_t *at = r;
    for (uint32_t b = 0; b < f->blocks.len; b++) at[b] = M_NONE;
    for (uint32_t k = 0; k < l->n; k++) bs[k] = *m_func_block(f, l->order[k]), at[l->order[k]] = k;
    memcpy(q, f->opnds.data, f->opnds.len * sizeof(m_opnd));
    w.blocks.data = p;
    w.blocks.len = l->n;
    w.opnds.data = q;
    w.entry = 0;
    for (uint32_t k = 0; k < l->n; k++)
        for (uint32_t i = bs[k].first; i != M_NONE; i = m_func_inst(f, i)->next)
            for (uint32_t j = 0; j < m_func_inst(f, i)->nops; j++) {
                m_opnd *o = m_func_opnd(&w, m_func_inst(f, i)->ops + j);
                if (o->kind == M_OK_BLOCK) o->reg = at[o->reg];
            }
    return w;
}

static m_func *frame_of(m_mod *m, m_func *f2, g_arena *a, const char *name, uint32_t s, const g_mod *g) {
    l_frame_out fo;
    CHECK(l_x64_frame(m, f2, a, &fo) == G_OK);
    if (fo.refused) {
        fprintf(stderr, "lower_test: %s @%s: no frame: %s\n", name, g_mod_sym(g, (g_sym){s})->name, fo.refused);
        CHECK(false);
        return nullptr;
    }
    g_memsink diag;
    g_memsink_init(&diag, a);
    if (m_verify_func(m, fo.f3, true, &diag.sink, nullptr) != G_OK) {
        fprintf(stderr, "lower_test: %s @%s: the framed function does not verify:\n%.*s", name, g_mod_sym(g, (g_sym){s})->name,
                (int)(diag.len > 3000 ? 3000 : diag.len), diag.data);
        CHECK(false);
        return nullptr;
    }
    for (uint32_t k = 0; k < f2->slots.len; k++) { /* each slot at its alignment: rbp is 16-aligned in the body */
        uint32_t al = m_func_slot(f2, k)->align, need = fo.slot_base[k] == T_RBP && al > 16 ? 0 : al;
        bool placed = need != 0 && (uint64_t)(fo.slot_off[k] % (int64_t)need) == 0;
        if (!placed) {
            CHECK(placed);
            fprintf(stderr, "lower_test: %s @%s: slot %u (align %u) placed at %lld from %s\n", name, g_mod_sym(g, (g_sym){s})->name, k, al,
                    (long long)fo.slot_off[k], fo.slot_base[k] == T_RBP ? "rbp" : "rbx");
            return nullptr;
        }
    }
    /* and apart: rbp's slots inside the frame under the saves, the outgoing area at the
     * bottom, none of them overlapping (sorted by place) */
    if (!fo.slot_off || f2->slots.len == 0) {
        CHECK(true);
    } else {
        int64_t (*iv)[2] = malloc((f2->slots.len + 2) * sizeof *iv);
        if (!iv) abort();
        uint32_t ni = 0;
        bool fits = true;
        for (uint32_t k = 0; k < f2->slots.len; k++) {
            const m_slot *sl = m_func_slot(f2, k);
            int64_t lo2, size = (int64_t)(sl->size ? sl->size : 1);
            if (sl->kind == M_SLOT_ARGS_IN) continue; /* the caller's */
            if (fo.slot_base[k] == T_RBX) continue;    /* placed at run time; their own area */
            if (fo.slot_base[k] == T_RSP) {
                if (sl->kind != M_SLOT_ARGS_OUT) fits = false;
                bool aligned_slots = false;
                for (uint32_t j = 0; j < f2->slots.len; j++) aligned_slots |= fo.slot_base[j] == T_RBX;
                if (aligned_slots) continue;
                lo2 = fo.slot_off[k] - (int64_t)fo.below;
                if ((uint64_t)size > fo.out) fits = false;
            } else {
                lo2 = fo.slot_off[k];
                if (sl->kind != M_SLOT_LOCAL) fits = false;
            }
            if (lo2 < -(int64_t)fo.below || lo2 + size > -(int64_t)fo.save_area) fits = false;
            iv[ni][0] = lo2, iv[ni][1] = lo2 + size, ni++;
        }
        qsort(iv, ni, sizeof *iv, cmp_iv);
        for (uint32_t k = 1; k < ni; k++) fits &= iv[k][0] >= iv[k - 1][1];
        free(iv);
        CHECK(fits);
        if (!fits) {
            fprintf(stderr, "lower_test: %s @%s: the frame's slots, saves and argument area overlap or leave the frame\n", name,
                    g_mod_sym(g, (g_sym){s})->name);
            return nullptr;
        }
    }
    uint32_t cb = 0, ci = 0;
    const char *why = cfi_check(m, fo.f3, &cb, &ci);
    if (why) {
        fprintf(stderr, "lower_test: %s @%s: frame notes, b%u i%u: %s\n", name, g_mod_sym(g, (g_sym){s})->name, cb, ci, why);
        CHECK(false);
        return nullptr;
    }
    T.framed++;
    if (lower_flags & L_F_LAYOUT) { /* then run as laid out */
        l_layout lay;
        CHECK(l_layout_func(m, fo.f3, a, &lay) == G_OK);
        why = layout_check(fo.f3, &lay);
        m_func w = why ? *fo.f3 : written_as(fo.f3, &lay, a);
        if (!why && m_verify_func(m, &w, true, &diag.sink, nullptr) != G_OK) why = "it no longer verifies";
        if (why) {
            fprintf(stderr, "%.*s", (int)(diag.len > 3000 ? 3000 : diag.len), diag.data);
            fprintf(stderr, "lower_test: %s @%s: block layout: %s\n", name, g_mod_sym(g, (g_sym){s})->name, why);
            CHECK(false);
            return nullptr;
        }
        T.laid++;
    }
    return fo.f3;
}

static void check_gmod(const char *name, g_mod *gp, bool strict, bool sweep);

static void check_module(const char *name, const char *text, size_t len, bool strict) {
    g_mod g;
    g_arena da;
    g_arena_init(&da, 0);
    g_memsink pd;
    g_memsink_init(&pd, &da);
    g_err pe = g_parse_mod(&g, text, len, &pd.sink);
    if (pe != G_OK) {
        fprintf(stderr, "lower_test: %s does not read:\n%.*s", name, (int)(pd.len > 2000 ? 2000 : pd.len), pd.data);
        g_arena_free(&da);
        CHECK(false);
        return;
    }
    g_arena_free(&da);
    check_gmod(name, &g, strict, false);
    g_mod_free(&g);
}

/* strict: the module is lowered whole, each function compared at least once. sweep: every
 * refusal has a reason this version leaves out on purpose. */
static void check_gmod(const char *name, g_mod *gp, bool strict, bool sweep) {
    const g_mod *g = gp;
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    l_out lo;
    g_err e = lower_with(g, &m, &a, &lo);
    CHECK(e == G_OK);
    if (e == G_OK) {
        for (uint32_t r = 0; r < lo.nrefused; r++) {
            T.refused++;
            count_reason(lo.refused[r].why);
            if (sweep && !expected_reason(lo.refused[r].why)) {
                fprintf(stderr, "lower_test: %s @%s refused: %s\n", name, g_mod_sym(g, (g_sym){lo.refused[r].sym})->name,
                        lo.refused[r].why);
                CHECK(false);
            }
        }
        if (strict) CHECK(lo.nrefused == 0);
        /* every lowered function allocated (all of them first: calls run the allocated callee),
         * checked by the verifier as allocated and by the allocation checker */
        m_func **allocated = calloc(g->syms.len + 1, sizeof *allocated);
        m_alloc_out *aouts = calloc(g->syms.len + 1, sizeof *aouts);
        m_func **framed = calloc(g->syms.len + 1, sizeof *framed);
        m_func **scanned = calloc(g->syms.len + 1, sizeof *scanned), **scan_f2 = calloc(g->syms.len + 1, sizeof *scan_f2);
        m_alloc_out *souts = calloc(g->syms.len + 1, sizeof *souts);
        if (!allocated || !aouts || !framed || !scanned || !scan_f2 || !souts) abort();
        for (uint32_t s = 0; s < g->syms.len; s++) {
            if (!lo.funcs[s] || m_verify_func(&m, lo.funcs[s], false, nullptr, nullptr) != G_OK) continue;
            m_alloc_out ao;
            /* every other function takes the callee-saved registers first, so frames must keep them */
            CHECK(m_alloc_spill(&m, lo.funcs[s], s % 2 ? M_ALLOC_CALLEE_SAVED_FIRST : 0, &a, &ao) == G_OK);
            if (ao.refused) {
                T.alloc_refused++;
                fprintf(stderr, "lower_test: %s @%s not allocated: %s\n", name, g_mod_sym(g, (g_sym){s})->name, ao.refused);
                CHECK(false);
                continue;
            }
            g_memsink diag;
            g_memsink_init(&diag, &a);
            bool good = m_verify_func(&m, ao.f2, true, &diag.sink, nullptr) == G_OK &&
                        m_check(&m, lo.funcs[s], ao.f2, ao.origin, ao.param_loc, &diag.sink, nullptr) == G_OK;
            CHECK(good);
            if (!good) {
                fprintf(stderr, "lower_test: %s @%s: the allocation is refused:\n%.*s", name, g_mod_sym(g, (g_sym){s})->name,
                        (int)(diag.len > 3000 ? 3000 : diag.len), diag.data);
                continue;
            }
            allocated[s] = ao.f2;
            aouts[s] = ao;
            T.allocated++;
            framed[s] = frame_of(&m, ao.f2, &a, name, s, g);
            if (framed[s]) { /* the source locations come through allocation and the frame, none added */
                uint32_t n1 = 0, n2 = 0;
                uint32_t *l1 = locs_of(lo.funcs[s], &n1), *l2 = locs_of(framed[s], &n2);
                bool same = n1 == n2 && (n1 == 0 || memcmp(l1, l2, n1 * sizeof *l1) == 0);
                CHECK(same);
                if (!same) fprintf(stderr, "lower_test: %s @%s: source locations lost or made up\n", name, g_mod_sym(g, (g_sym){s})->name);
                T.locs += n1;
                free(l1);
                free(l2);
            }
        }
        /* and by linear scan: checked the same way, framed, its moves counted against the other's */
        for (uint32_t s = 0; s < g->syms.len; s++) {
            if (!allocated[s]) continue;
            m_alloc_out ao;
            CHECK(m_alloc_scan(&m, lo.funcs[s], &a, &ao) == G_OK);
            if (ao.refused || !ao.f2) {
                fprintf(stderr, "lower_test: %s @%s not allocated by linear scan: %s\n", name, g_mod_sym(g, (g_sym){s})->name,
                        ao.refused ? ao.refused : "?");
                CHECK(false);
                continue;
            }
            if (lower_flags & L_F_ISEL) { /* as l_compile does; the frame gives every register back here */
                CHECK(l_late(&m, lo.funcs[s], &ao, X64_KEEPS, &a) == G_OK);
                uint32_t bare = 0;
                for (uint32_t b = 0; b < ao.f2->blocks.len; b++) bare += m_func_block(ao.f2, b)->bare;
                T.late += bare != 0;
                T.late_part += bare != 0 && bare != ao.f2->blocks.len;
            }
            g_memsink diag;
            g_memsink_init(&diag, &a);
            bool good = m_verify_func(&m, ao.f2, true, &diag.sink, nullptr) == G_OK &&
                        m_check(&m, lo.funcs[s], ao.f2, ao.origin, ao.param_loc, &diag.sink, nullptr) == G_OK;
            CHECK(good);
            if (!good) {
                fprintf(stderr, "lower_test: %s @%s: the linear-scan allocation is refused:\n%.*s", name, g_mod_sym(g, (g_sym){s})->name,
                        (int)(diag.len > 3000 ? 3000 : diag.len), diag.data);
                continue;
            }
            scan_f2[s] = ao.f2;
            souts[s] = ao;
            T.scanned++;
            for (uint32_t i = 0; i < ao.f2->insts.len; i++) T.moves_scan += ao.origin[i] == M_NONE;
            for (uint32_t i = 0; i < allocated[s]->insts.len; i++) T.moves_spill += aouts[s].origin[i] == M_NONE;
            for (uint32_t v = 0; v < lo.funcs[s]->vregs.len; v++) T.in_regs += m_func_vreg(lo.funcs[s], v)->cls != M_RC_FLAGS;
            T.spilled += ao.f2->slots.len - lo.funcs[s]->slots.len; /* spill slots (and the one moves park in) */
            scanned[s] = frame_of(&m, ao.f2, &a, name, s, g);
        }
        for (uint32_t s = 0; s < g->syms.len; s++) {
            if (g_mod_sym(g, (g_sym){s})->kind != G_SK_FUNC) continue;
            T.funcs++;
            if (!lo.funcs[s]) continue;
            T.lowered++;
            g_memsink diag;
            g_memsink_init(&diag, &a);
            m_vrule first;
            g_err ve = m_verify_func(&m, lo.funcs[s], false, &diag.sink, &first);
            CHECK(ve == G_OK);
            if (ve != G_OK) {
                fprintf(stderr, "lower_test: %s @%s does not verify:\n%.*s", name, g_mod_sym(g, (g_sym){s})->name,
                        (int)(diag.len > 3000 ? 3000 : diag.len), diag.data);
                continue;
            }
            const char *why = nullptr;
            bool shape = no_critical_edges(lo.funcs[s], &why);
            CHECK(shape);
            if (!shape) {
                fprintf(stderr, "lower_test: %s @%s: %s\n", name, g_mod_sym(g, (g_sym){s})->name, why);
                continue;
            }
            /* liveness of the lowered code, against its definition */
            m_live lv;
            CHECK(m_live_build(&m, lo.funcs[s], &a, &lv) == G_OK);
            unsigned lbad = live_check(&m, lo.funcs[s], &lv, 20000, stderr);
            T.live_checked++;
            CHECK(lbad == 0);
            if (lbad) fprintf(stderr, "lower_test: %s @%s: liveness disagrees %u times\n", name, g_mod_sym(g, (g_sym){s})->name, lbad);
            long dep0 = T.addr_dep;
            unsigned nc = check_func(g, &m, &lo, framed, scanned, s);
            if (nc) cover_region(g, g_mod_sym(g, (g_sym){s})->body);
            /* a function named addr_... must look at addresses: every case address-dependent */
            if (strict && strncmp(g_mod_sym(g, (g_sym){s})->name, "addr_", 5) == 0) {
                CHECK(nc == 0 && T.addr_dep > dep0);
            } else if (strict && nc == 0) {
                fprintf(stderr, "lower_test: %s @%s: no case compared\n", name, g_mod_sym(g, (g_sym){s})->name);
                CHECK(false);
            }
        }
        /* the sweep: each allocation broken one step; what the checker lets through must
         * still agree with the interpreter */
        for (uint32_t s = 0; sweep && s < g->syms.len; s++) {
            if (!allocated[s]) continue;
            brk_rng = 0x9e3779b97f4a7c15ull ^ ((uint64_t)T.allocated << 20) ^ s;
            brk b = break_once(allocated[s], aouts[s].origin);
            if (b.kind == 0) continue;
            if (m_check(&m, lo.funcs[s], allocated[s], aouts[s].origin, aouts[s].param_loc, nullptr, nullptr) != G_OK) {
                T.breaks_refused++;
            } else {
                tally keep = T;
                int f0 = failures;
                m_func *was = framed[s];
                framed[s] = frame_of(&m, allocated[s], &a, name, s, g);
                unsigned nc = framed[s] ? check_func(g, &m, &lo, framed, nullptr, s) : 0;
                framed[s] = was;
                T = keep;
                if (nc > 0) T.breaks_accepted++;
                if (failures != f0)
                    fprintf(stderr, "lower_test: %s @%s: the checker accepted a broken allocation (%s) that runs wrong\n", name,
                            g_mod_sym(g, (g_sym){s})->name, b.kind == 1 ? "a move dropped" : "a register changed");
            }
            unbreak(allocated[s], &b);
        }
        for (uint32_t s = 0; sweep && s < g->syms.len; s++) { /* the same for linear scan */
            if (!scan_f2[s]) continue;
            brk_rng = 0x51ed270b27a3c1f5ull ^ ((uint64_t)T.scanned << 20) ^ s;
            brk b = break_once(scan_f2[s], souts[s].origin);
            if (b.kind == 0) continue;
            l_late_plan_t plan;
            const char *unlike = nullptr; /* a bare block that names a register to give back: the frame refuses it */
            CHECK(l_late_plan(&m, scan_f2[s], X64_KEEPS, &a, &plan, &unlike) == G_OK);
            if (unlike || m_check(&m, lo.funcs[s], scan_f2[s], souts[s].origin, souts[s].param_loc, nullptr, nullptr) != G_OK) {
                T.scan_breaks_refused++;
            } else {
                tally keep = T;
                int f0 = failures;
                m_func *was = scanned[s];
                scanned[s] = frame_of(&m, scan_f2[s], &a, name, s, g);
                unsigned nc = scanned[s] ? check_func(g, &m, &lo, nullptr, scanned, s) : 0;
                scanned[s] = was;
                T = keep;
                if (nc > 0) T.scan_breaks_accepted++;
                if (failures != f0)
                    fprintf(stderr, "lower_test: %s @%s: the checker accepted a broken linear-scan allocation (%s) that runs wrong\n", name,
                            g_mod_sym(g, (g_sym){s})->name, b.kind == 1 ? "a move dropped" : "a register changed");
            }
            unbreak(scan_f2[s], &b);
        }
        free(souts);
        free(scan_f2);
        free(scanned);
        free(framed);
        free(aouts);
        free(allocated);
    }
    g_arena_free(&a);
    m_mod_free(&m);
}

/* ---- the module written here --------------------------------------------------------------------- */

typedef struct {
    char *s;
    size_t len, cap;
} buf;
static void put(buf *b, const char *fmt, ...) {
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int n = vsnprintf(b->s + b->len, b->cap - b->len, fmt, ap);
        va_end(ap);
        if (n >= 0 && (size_t)n < b->cap - b->len) {
            b->len += (size_t)n;
            return;
        }
        b->cap = b->cap * 2 + (size_t)n + 64;
        b->s = realloc(b->s, b->cap);
        if (!b->s) abort();
    }
}

static const char *const ints[] = {"i1", "i8", "i16", "i32", "i64", "i128"};

/* An operation's name as part of a function's name: dots become underscores. */
static const char *fname(const char *op) {
    static char names[8][16];
    static unsigned next;
    char *o = names[next++ % 8];
    size_t i = 0;
    for (; op[i] && i < 15; i++) o[i] = op[i] == '.' ? '_' : op[i];
    o[i] = 0;
    return o;
}

static void written_module(buf *b) {
    put(b, "gir 1 ptrbits=64\ntrap 1 \"one\" exit=101\ntrap 2 \"two\" exit=102\n");
    put(b, "data @g x\"2a00000000000000\" align=8\ndata @h x\"00000000000000000000000000000000\" align=8\n"
           "data @bytes x\"0102030405060708090a0b0c0d0e0f10\" align=1\n");
    static const char *const bins[] = {"add", "sub", "and", "or", "xor", "mul", "mulhi.s", "mulhi.u", "shl", "shr.s", "shr.u", "rotl"};
    static const char *const divs[] = {"div.s", "div.u", "rem.s", "rem.u"};
    static const char *const ovfs[] = {"addo.s", "addo.u", "subo.s", "subo.u", "mulo.s", "mulo.u"};
    static const char *const uns[] = {"clz", "ctz", "popcnt", "bswap"};
    static const char *const preds[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    for (unsigned t = 0; t < 6; t++) {
        const char *ty = ints[t];
        for (unsigned o = 0; o < sizeof bins / sizeof bins[0]; o++)
            put(b, "func @%s_%s(%%a: %s, %%b: %s) -> (%s) {\n  %%r: %s = %s %%a, %%b\n  return %%r\n}\n", fname(bins[o]), ty, ty, ty,
                ty, ty, bins[o]);
        for (unsigned o = 0; o < sizeof divs / sizeof divs[0]; o++) {
            put(b, "func @%s_%s(%%a: %s, %%b: %s, $s) -> (%s, st) {\n  %%r: %s, $t = %s %%a, %%b, $s\n  return %%r, $t\n}\n",
                fname(divs[o]), ty, ty, ty, ty, ty, divs[o]);
            /* the .nt form, only where neither a zero divisor nor MIN / -1 can come in: the
             * divisor is odd, and positive when signed (no such i1 divisor when signed) */
            bool sgn = divs[o][4] == 's';
            if (sgn && t == 0) continue;
            static const char *const maxes[] = {"0", "0x7f", "0x7fff", "0x7fffffff", "0x7fffffffffffffff",
                                                "0x7fffffffffffffffffffffffffffffff"};
            put(b, "func @%s_nt_%s(%%a: %s, %%b: %s) -> (%s) {\n  %%one: %s = const 1\n  %%max: %s = const %s\n"
                   "  %%p: %s = %s %%b, %%max\n  %%c: %s = or %%p, %%one\n  %%r: %s = %s.nt %%a, %%c\n  return %%r\n}\n",
                fname(divs[o]), ty, ty, ty, ty, ty, ty, sgn ? maxes[t] : "1", ty, sgn ? "and" : "or", ty, ty, divs[o]);
        }
        for (unsigned o = 0; o < sizeof ovfs / sizeof ovfs[0]; o++)
            put(b, "func @%s_%s(%%a: %s, %%b: %s) -> (%s, i1) {\n  %%r: %s, %%o: i1 = %s %%a, %%b\n  return %%r, %%o\n}\n",
                fname(ovfs[o]), ty, ty, ty, ty, ty, ovfs[o]);
        /* a constant on either side, as an instruction may hold it: with and against the sign of its width */
        static const char *const ks[] = {"0", "1", "2", "-1", "-2", "127", "-128", "0xff", "0x7fff", "-32768", "0x7fffffff", "-2147483648", "0xffffffff", "0x80000000"};
        static const unsigned kneed[] = {8, 8, 8, 8, 8, 8, 8, 8, 16, 16, 32, 32, 32, 32}, kbits[] = {1, 8, 16, 32, 64, 128};
        for (unsigned o = 0; o < sizeof ovfs / sizeof ovfs[0]; o++)
            for (unsigned k = 0; k < sizeof ks / sizeof ks[0]; k++)
                for (unsigned left = 0; left < 2 && kneed[k] <= kbits[t]; left++)
                    put(b, "func @%s_k%u_%u_%s(%%a: %s) -> (%s, i1) {\n  %%k: %s = const %s\n  %%r: %s, %%o: i1 = %s %s\n  return %%r, %%o\n}\n",
                        fname(ovfs[o]), k, left, ty, ty, ty, ty, ks[k], ty, ovfs[o], left ? "%k, %a" : "%a, %k");
        /* one value in both places: one vreg under two constraints in one instruction */
        for (unsigned o = 0; o < sizeof bins / sizeof bins[0]; o++)
            put(b, "func @%s_same_%s(%%a: %s) -> (%s) {\n  %%r: %s = %s %%a, %%a\n  return %%r\n}\n", fname(bins[o]), ty, ty, ty, ty,
                bins[o]);
        for (unsigned o = 0; o < sizeof divs / sizeof divs[0]; o++)
            put(b, "func @%s_same_%s(%%a: %s, $s) -> (%s, st) {\n  %%r: %s, $t = %s %%a, %%a, $s\n  return %%r, $t\n}\n",
                fname(divs[o]), ty, ty, ty, ty, divs[o]);
        for (unsigned o = 0; o < sizeof ovfs / sizeof ovfs[0]; o++)
            put(b, "func @%s_same_%s(%%a: %s) -> (%s, i1) {\n  %%r: %s, %%o: i1 = %s %%a, %%a\n  return %%r, %%o\n}\n",
                fname(ovfs[o]), ty, ty, ty, ty, ovfs[o]);
        for (unsigned o = 0; o < sizeof uns / sizeof uns[0]; o++)
            put(b, "func @%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = %s %%a\n  return %%r\n}\n", uns[o], ty, ty, ty, ty, uns[o]);
        put(b, "func @trapif_%s(%%a: %s, %%b: %s, $s) -> (%s, st) {\n  %%c: i1 = icmp.ugt %%a, %%b\n  $t = trapif %%c, $s code=1\n"
               "  return %%a, $t\n}\n", ty, ty, ty, ty);
        for (unsigned p = 0; p < 10; p++)
            put(b, "func @icmp_%s_%s(%%a: %s, %%b: %s) -> (i1) {\n  %%r: i1 = icmp.%s %%a, %%b\n  return %%r\n}\n", preds[p], ty, ty, ty,
                preds[p]);
        put(b, "func @select_%s(%%c: i1, %%a: %s, %%b: %s) -> (%s) {\n  %%r: %s = select %%c, %%a, %%b\n  return %%r\n}\n", ty, ty, ty, ty,
            ty);
        for (unsigned u = t + 1; u < 6; u++) {
            const char *W = ints[u];
            put(b, "func @zext_%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = zext %%a\n  return %%r\n}\n", ty, W, ty, W, W);
            put(b, "func @sext_%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = sext %%a\n  return %%r\n}\n", ty, W, ty, W, W);
            put(b, "func @trunc_%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = trunc %%a\n  return %%r\n}\n", W, ty, W, ty, ty);
        }
        /* constants that fit the type: unsigned below 2^w or signed in range */
        static const char *const consts[] = {"0", "1", "-1", "127", "-128", "0xff", "0x7fff", "-32768", "0xffff",
                                             "0x7fffffff", "-2147483648", "0xffffffff", "0x123456789abcdef0",
                                             "0xfedcba98765432100123456789abcdef", "-9223372036854775809"};
        static const unsigned need[] = {1, 1, 8, 8, 8, 8, 16, 16, 16, 32, 32, 32, 64, 128, 128};
        static const unsigned bits[] = {1, 8, 16, 32, 64, 128};
        for (unsigned c = 0; c < 15; c++)
            if (need[c] <= bits[t])
                put(b, "func @const%u_%s() -> (%s) {\n  %%r: %s = const %s\n  return %%r\n}\n", c, ty, ty, ty, consts[c]);
    }
    /* i128 beyond single operations: arguments past the registers (two places, never one of
     * each), three results, memory, a loop carrying one, a switch on one, a tail call */
    put(b, "func @w_many(%%a: i64, %%b: i64, %%c: i64, %%d: i64, %%e: i64, %%w: i128, %%v: i128, %%f: i64, $s) -> (i128, i64, st) {\n"
           "  %%s: i128 = sub %%w, %%v\n  %%fw: i128 = zext %%f\n  %%t: i128 = add %%s, %%fw\n  %%x: i64 = xor %%a, %%e\n"
           "  %%y: i64 = sub %%x, %%b\n  %%z: i64 = add %%y, %%c\n  %%q: i64 = mul %%z, %%d\n  return %%t, %%q, $s\n}\n"
           "func @w_many_call(%%x: i128, %%n: i64, $s) -> (i128, i64, st) {\n  %%one: i128 = const 1\n  %%y: i128 = shl %%x, %%one\n"
           "  %%r: i128, %%q: i64, $t = call @w_many(%%n, %%n, %%n, %%n, %%n, %%y, %%x, %%n, $s)\n  return %%r, %%q, $t\n}\n"
           "func @w_four(%%a: i64, %%b: i64, %%c: i64, %%d: i64, %%w: i128) -> (i128) {\n  %%r: i128 = shr.s %%w, %%w\n  return %%r\n}\n"
           "func @w_three(%%a: i128, $s) -> (i128, i128, i128, st) {\n  %%one: i128 = const 1\n  %%b: i128 = add %%a, %%one\n"
           "  %%c: i128 = xor %%a, %%b\n  return %%c, %%a, %%b, $s\n}\n"
           "func @w_three_call(%%a: i128, $s) -> (i128, st) {\n  %%x: i128, %%y: i128, %%z: i128, $t = call @w_three(%%a, $s)\n"
           "  %%d: i128 = sub %%x, %%y\n  %%e: i128 = mul %%d, %%z\n  return %%e, $t\n}\n"
           "func @w_mem(%%a: i128, $s) -> (i128, i128, st) {\n  %%p: ptr = symaddr @h\n  $1 = store %%p, %%a, $s align=8\n"
           "  %%x: i128, $2 = load %%p, $1 align=8\n  %%q: ptr = symaddr @bytes\n  %%y: i128, $3 = load %%q, $2 align=1\n"
           "  %%one: i128 = const 1\n  %%z: i128 = add %%x, %%one\n  return %%z, %%y, $3\n}\n"
           "func @w_loop(%%x: i128, %%n: i8) -> (i128) {\n  %%z: i8 = const 0\n  %%one: i8 = const 1\n  %%k: i128 = const 3\n"
           "  %%r: i128 = loop (%%v: i128 = %%x, %%i: i8 = %%n) {\n    %%d: i1 = icmp.eq %%i, %%z\n"
           "    if %%d {\n      exit 1, %%v\n    } else {\n      yield\n    }\n"
           "    %%v2: i128 = mul %%v, %%k\n    %%i2: i8 = sub %%i, %%one\n    next %%v2, %%i2\n  }\n  return %%r\n}\n"
           "func @w_switch(%%x: i128) -> (i32) {\n  %%r: i32 = switch %%x {\n"
           "    case 0x123456789abcdef0 {\n      %%a: i32 = const 1\n      yield %%a\n    }\n"
           "    case 64 {\n      %%b: i32 = const 2\n      yield %%b\n    }\n"
           "    case 0 {\n      %%c: i32 = const 3\n      yield %%c\n    }\n"
           "    default {\n      %%d: i32 = const 4\n      yield %%d\n    }\n  }\n  return %%r\n}\n"
           "func @w_addst(%%a: i128, %%b: i128, $s) -> (i128, st) {\n  %%r: i128 = add %%a, %%b\n  return %%r, $s\n}\n"
           "func @w_tail(%%a: i128, %%b: i128, $s) -> (i128, st) {\n  tailcall @w_addst(%%a, %%b, $s)\n}\n");
    /* floats: each operation at both widths, every comparison, every conversion to and from
     * every integer width, constants at the edges, memory, calls with floats past the
     * registers and several float results, a loop carrying a float */
    static const char *const flts[] = {"f32", "f64"};
    static const char *const fbins[] = {"fadd", "fsub", "fmul", "fdiv", "fmin", "fmax"};
    static const char *const funs[] = {"fsqrt", "fneg", "fabs"};
    static const char *const fpreds[] = {"oeq", "one", "olt", "ole", "ogt", "oge", "ord",
                                         "ueq", "une", "ult", "ule", "ugt", "uge", "uno"};
    static const char *const fconsts[] = {"0x0p+0", "-0x0p+0", "0x1.8p+0", "-0x1p+63", "inf", "-inf", "nan", "nan:0x1"};
    static const char *const tiny[] = {"0x0.000002p-126", "0x0.0000000000001p-1022"}; /* the smallest subnormal */
    for (unsigned t = 0; t < 2; t++) {
        const char *ty = flts[t];
        for (unsigned o = 0; o < sizeof fbins / sizeof fbins[0]; o++) {
            put(b, "func @%s_%s(%%a: %s, %%b: %s) -> (%s) {\n  %%r: %s = %s %%a, %%b\n  return %%r\n}\n", fbins[o], ty, ty, ty, ty, ty,
                fbins[o]);
            put(b, "func @%s_same_%s(%%a: %s) -> (%s) {\n  %%r: %s = %s %%a, %%a\n  return %%r\n}\n", fbins[o], ty, ty, ty, ty, fbins[o]);
        }
        for (unsigned o = 0; o < sizeof funs / sizeof funs[0]; o++)
            put(b, "func @%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = %s %%a\n  return %%r\n}\n", funs[o], ty, ty, ty, ty, funs[o]);
        for (unsigned p = 0; p < 14; p++)
            put(b, "func @fcmp_%s_%s(%%a: %s, %%b: %s) -> (i1) {\n  %%r: i1 = fcmp.%s %%a, %%b\n  return %%r\n}\n", fpreds[p], ty, ty, ty,
                fpreds[p]);
        put(b, "func @select_%s(%%c: i1, %%a: %s, %%b: %s) -> (%s) {\n  %%r: %s = select %%c, %%a, %%b\n  return %%r\n}\n", ty, ty, ty, ty,
            ty);
        for (unsigned c = 0; c < sizeof fconsts / sizeof fconsts[0]; c++)
            put(b, "func @fconst%u_%s() -> (%s) {\n  %%r: %s = const %s\n  return %%r\n}\n", c, ty, ty, ty, fconsts[c]);
        put(b, "func @fconst_tiny_%s() -> (%s) {\n  %%r: %s = const %s\n  return %%r\n}\n", ty, ty, ty, tiny[t]);
        for (unsigned u = 0; u < 6; u++) {
            const char *it = ints[u];
            for (unsigned sg = 0; sg < 2; sg++) {
                const char *s = sg ? "s" : "u";
                put(b, "func @fcvt_%s_%s_%s(%%a: %s, $s) -> (%s, st) {\n  %%r: %s, $t = fcvt.%s %%a, $s\n  return %%r, $t\n}\n", s, ty, it,
                    ty, it, it, s);
                /* the .nt form: a value out of range makes g_run stop on the false proof (skipped) */
                put(b, "func @fcvt_nt_%s_%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = fcvt.%s.nt %%a\n  return %%r\n}\n", s, ty, it, ty, it, it, s);
                put(b, "func @itof_%s_%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = itof.%s %%a\n  return %%r\n}\n", s, it, ty, it, ty, ty, s);
            }
        }
        const char *bt = t ? "i64" : "i32";
        put(b, "func @bitcast_%s(%%a: %s) -> (%s) {\n  %%r: %s = bitcast %%a\n  return %%r\n}\n", ty, ty, bt, bt);
        put(b, "func @bitcast_to_%s(%%a: %s) -> (%s) {\n  %%r: %s = bitcast %%a\n  return %%r\n}\n", ty, bt, ty, ty);
        put(b, "func @fmem_%s(%%a: %s, %%b: %s, $s) -> (%s, %s, st) {\n  %%p: ptr = symaddr @h\n  %%k: i64 = const 8\n"
               "  %%q: ptr = ptradd %%p, %%k\n  $1 = store %%p, %%a, $s align=8\n  $2 = store %%q, %%b, $1 align=4\n"
               "  %%x: %s, $3 = load %%q, $2 align=4\n  %%y: %s, $4 = load %%p, $3 align=1\n  return %%x, %%y, $4\n}\n",
            ty, ty, ty, ty, ty, ty, ty);
    }
    put(b, "func @fext(%%a: f32) -> (f64) {\n  %%r: f64 = fext %%a\n  return %%r\n}\n"
           "func @ftrunc(%%a: f64) -> (f32) {\n  %%r: f32 = ftrunc %%a\n  return %%r\n}\n");
    /* ten floats and three integers: two floats and none of the integers on the stack */
    put(b, "func @fmany(%%a: f64, %%i: i64, %%b: f32, %%c: f64, %%d: f64, %%j: i8, %%e: f64, %%f: f32, %%g: f64, %%h: f64, %%k: f32, "
           "%%l: f64, %%m: i32, $s) -> (f64, i64, st) {\n"
           "  %%l2: f64 = fext %%k\n  %%s1: f64 = fsub %%l, %%l2\n  %%s2: f64 = fmul %%s1, %%a\n  %%b2: f64 = fext %%b\n"
           "  %%s3: f64 = fadd %%s2, %%b2\n  %%s4: f64 = fsub %%s3, %%h\n  %%f2: f64 = fext %%f\n  %%s5: f64 = fdiv %%s4, %%f2\n"
           "  %%s6: f64 = fadd %%s5, %%c\n  %%s7: f64 = fadd %%s6, %%d\n  %%s8: f64 = fsub %%s7, %%e\n  %%s9: f64 = fmul %%s8, %%g\n"
           "  %%jw: i64 = sext %%j\n  %%mw: i64 = zext %%m\n  %%t: i64 = sub %%i, %%jw\n  %%u: i64 = xor %%t, %%mw\n  return %%s9, %%u, $s\n}\n"
           "func @fmany_call(%%x: f64, %%y: f32, %%n: i64, $s) -> (f64, i64, st) {\n"
           "  %%one: f64 = const 0x1p+0\n  %%x1: f64 = fadd %%x, %%one\n  %%h: f32 = const 0x1.8p+1\n  %%y1: f32 = fmul %%y, %%h\n"
           "  %%j: i8 = trunc %%n\n  %%m: i32 = trunc %%n\n"
           "  %%r: f64, %%q: i64, $t = call @fmany(%%x, %%n, %%y, %%x1, %%x, %%j, %%one, %%y1, %%x1, %%x, %%y, %%one, %%m, $s)\n"
           "  return %%r, %%q, $t\n}\n");
    /* four float results, ints between them; a caller that mixes them; a tail call with floats */
    put(b, "func @fquad(%%a: f64, %%b: f32, $s) -> (f32, i32, f64, f64, i1, f32, st) {\n"
           "  %%a2: f64 = fneg %%a\n  %%b2: f32 = fabs %%b\n  %%c: i1 = fcmp.olt %%a, %%a2\n  %%i: i32 = bitcast %%b2\n"
           "  return %%b2, %%i, %%a2, %%a, %%c, %%b, $s\n}\n"
           "func @fquad_call(%%a: f64, %%b: f32, $s) -> (f64, st) {\n"
           "  %%p: f32, %%i: i32, %%q: f64, %%r: f64, %%c: i1, %%t: f32, $1 = call @fquad(%%a, %%b, $s)\n"
           "  %%pw: f64 = fext %%p\n  %%tw: f64 = fext %%t\n  %%u: f64 = fadd %%pw, %%q\n  %%v: f64 = fsub %%u, %%r\n"
           "  %%w: f64 = fmul %%v, %%tw\n  %%z: f64 = select %%c, %%w, %%u\n  %%iw: f64 = itof.u %%i\n  %%o: f64 = fadd %%z, %%iw\n"
           "  return %%o, $1\n}\n"
           "func @ftail(%%a: f64, %%b: f32, $s) -> (f64, st) {\n  tailcall @fquad_call(%%a, %%b, $s)\n}\n");
    /* results past the registers: eight integers (two in memory), six floats (two in memory),
     * an i128 that would straddle the last register (both halves in memory), narrow ones in
     * memory; their callers, one also passing arguments on the stack; tail calls with stack
     * arguments and memory results, one to itself */
    put(b, "func @r8(%%a: i64, %%n: i8, $s) -> (i64, i64, i64, i64, i64, i64, i64, i8, st) {\n"
           "  %%one: i64 = const 1\n  %%b: i64 = add %%a, %%one\n  %%c: i64 = add %%b, %%one\n  %%d: i64 = xor %%a, %%c\n"
           "  %%e: i64 = sub %%d, %%b\n  %%f: i64 = mul %%e, %%c\n  %%g: i64 = shl %%a, %%one\n  %%k: i8 = const 1\n"
           "  %%m: i8 = add %%n, %%k\n  return %%a, %%b, %%c, %%d, %%e, %%f, %%g, %%m, $s\n}\n"
           "func @r8_call(%%a: i64, %%n: i8, $s) -> (i64, i8, st) {\n"
           "  %%p: i64, %%q: i64, %%r: i64, %%t: i64, %%u: i64, %%v: i64, %%w: i64, %%m: i8, $t = call @r8(%%a, %%n, $s)\n"
           "  %%x1: i64 = sub %%w, %%p\n  %%x2: i64 = xor %%x1, %%v\n  %%x3: i64 = add %%x2, %%u\n  %%x4: i64 = mul %%x3, %%t\n"
           "  %%x5: i64 = sub %%x4, %%r\n  %%x6: i64 = add %%x5, %%q\n  return %%x6, %%m, $t\n}\n"
           "func @f6(%%a: f64, %%b: f32, $s) -> (f64, f32, f64, f32, f64, f32, st) {\n"
           "  %%c: f64 = fneg %%a\n  %%d: f32 = fabs %%b\n  %%h: f64 = const 0x1.8p+0\n  %%e: f64 = fmul %%a, %%h\n"
           "  %%k: f32 = const 0x1p-1\n  %%f: f32 = fadd %%b, %%k\n  return %%a, %%b, %%c, %%d, %%e, %%f, $s\n}\n"
           "func @f6_call(%%a: f64, %%b: f32, $s) -> (f64, f32, st) {\n"
           "  %%p: f64, %%q: f32, %%r: f64, %%t: f32, %%u: f64, %%v: f32, $t = call @f6(%%a, %%b, $s)\n"
           "  %%x: f64 = fadd %%p, %%r\n  %%y: f64 = fsub %%x, %%u\n  %%z: f32 = fsub %%t, %%v\n  %%w: f32 = fmul %%z, %%q\n"
           "  return %%y, %%w, $t\n}\n"
           "func @w5(%%a: i64, %%x: i128, $s) -> (i64, i64, i64, i64, i64, i128, i16, st) {\n"
           "  %%one: i64 = const 1\n  %%b: i64 = add %%a, %%one\n  %%c: i64 = add %%b, %%one\n  %%d: i64 = add %%c, %%one\n"
           "  %%e: i64 = add %%d, %%one\n  %%k: i128 = const 3\n  %%y: i128 = mul %%x, %%k\n  %%h: i16 = trunc %%a\n"
           "  return %%a, %%b, %%c, %%d, %%e, %%y, %%h, $s\n}\n"
           "func @w5_call(%%a: i64, %%x: i128, $s) -> (i128, i64, i16, st) {\n"
           "  %%p: i64, %%q: i64, %%r: i64, %%t: i64, %%u: i64, %%y: i128, %%h: i16, $t = call @w5(%%a, %%x, $s)\n"
           "  %%s1: i64 = add %%p, %%q\n  %%s2: i64 = sub %%s1, %%r\n  %%s3: i64 = xor %%s2, %%t\n  %%s4: i64 = add %%s3, %%u\n"
           "  return %%y, %%s4, %%h, $t\n}\n"
           "func @r8_stack(%%a: i64, %%b: i64, %%c: i64, %%d: i64, %%e: i64, %%f: i64, %%g: i64, %%h: i64, $s) -> "
           "(i64, i64, i64, i64, i64, i64, i64, i64, st) {\n  %%x: i64 = add %%g, %%h\n"
           "  return %%h, %%g, %%f, %%e, %%d, %%c, %%b, %%x, $s\n}\n"
           "func @r8_stack_call(%%a: i64, $s) -> (i64, i64, st) {\n  %%one: i64 = const 1\n  %%b: i64 = add %%a, %%one\n"
           "  %%p1: i64, %%p2: i64, %%p3: i64, %%p4: i64, %%p5: i64, %%p6: i64, %%p7: i64, %%p8: i64, $t = "
           "call @r8_stack(%%a, %%b, %%a, %%b, %%a, %%b, %%a, %%one, $s)\n"
           "  %%x: i64 = sub %%p8, %%p1\n  %%y: i64 = xor %%p7, %%p2\n  return %%x, %%y, $t\n}\n"
           "func @tail_stack(%%a: i64, %%b: i64, $s) -> (i64, i64, i64, i64, i64, i64, i64, i64, st) {\n"
           "  tailcall @r8_stack(%%b, %%a, %%b, %%a, %%b, %%a, %%b, %%a, $s)\n}\n"
           "func @tail_self(%%a: i64, %%b: i64, %%c: i64, %%d: i64, %%e: i64, %%f: i64, %%g: i64, %%n: i8, $s) -> "
           "(i64, i64, i64, i64, i64, i64, i64, st) {\n  %%z: i8 = const 0\n  %%t: i1 = icmp.eq %%n, %%z\n"
           "  if %%t {\n    return %%a, %%b, %%c, %%d, %%e, %%f, %%g, $s\n  } else {\n    yield\n  }\n"
           "  %%one: i8 = const 1\n  %%m: i8 = sub %%n, %%one\n  %%w: i64 = zext %%n\n  %%g2: i64 = add %%g, %%w\n"
           "  tailcall @tail_self(%%g2, %%a, %%b, %%c, %%d, %%e, %%f, %%m, $s)\n}\n"
           /* past the simulator's call depth (1,000): only a jump gets there, a call is too deep */
           "func @tail_count(%%n: i32, %%a: i64, %%b: i64, %%c: i64, %%d: i64, %%e: i64, %%f: i64, %%g: i64, $s) -> (i64, i64, st) {\n"
           "  %%z: i32 = const 0\n  %%t: i1 = icmp.eq %%n, %%z\n"
           "  if %%t {\n    return %%a, %%g, $s\n  } else {\n    yield\n  }\n"
           "  %%one: i32 = const 1\n  %%m: i32 = sub %%n, %%one\n  %%w: i64 = zext %%n\n  %%a2: i64 = add %%a, %%w\n"
           "  %%g2: i64 = xor %%g, %%w\n  tailcall @tail_count(%%m, %%a2, %%g, %%b, %%c, %%d, %%e, %%g2, $s)\n}\n"
           "func @tail_deep(%%k: i8, $s) -> (i64, i64, st) {\n  %%kw: i32 = zext %%k\n  %%base: i32 = const 2000\n"
           "  %%n: i32 = add %%kw, %%base\n  %%z: i64 = const 0\n"
           "  %%r: i64, %%q: i64, $t = call @tail_count(%%n, %%z, %%z, %%z, %%z, %%z, %%z, %%z, $s)\n  return %%r, %%q, $t\n}\n");
    /* a float carried round a loop: n halvings of x, then x + n */
    put(b, "func @fhalve(%%x: f64, %%n: i8) -> (f64) {\n"
           "  %%z: i8 = const 0\n  %%one: i8 = const 1\n  %%half: f64 = const 0x1p-1\n"
           "  %%r: f64 = loop (%%v: f64 = %%x, %%i: i8 = %%n) {\n"
           "    %%d: i1 = icmp.eq %%i, %%z\n"
           "    if %%d {\n      exit 1, %%v\n    } else {\n      yield\n    }\n"
           "    %%v2: f64 = fmul %%v, %%half\n    %%i2: i8 = sub %%i, %%one\n    next %%v2, %%i2\n  }\n"
           "  %%nf: f64 = itof.u %%n\n  %%s: f64 = fadd %%r, %%nf\n  return %%s\n}\n");
    /* control: nested loops, a switch on i64 with wide cases, exits two deep, calls, traps */
    put(b, "func @tri(%%n: i64) -> (i64) {\n"
           "  %%z: i64 = const 0\n  %%one: i64 = const 1\n"
           "  %%r: i64 = loop (%%i: i64 = %%n, %%acc: i64 = %%z) {\n"
           "    %%d: i1 = icmp.eq %%i, %%z\n"
           "    if %%d {\n      exit 1, %%acc\n    } else {\n      yield\n    }\n"
           "    %%a2: i64 = add %%acc, %%i\n    %%i2: i64 = sub %%i, %%one\n    next %%i2, %%a2\n  }\n"
           "  return %%r\n}\n");
    put(b, "func @wide(%%x: i64) -> (i32) {\n"
           "  %%r: i32 = switch %%x {\n"
           "    case 0x123456789abcdef0 {\n      %%a: i32 = const 1\n      yield %%a\n    }\n"
           "    case -1 {\n      %%b: i32 = const 2\n      yield %%b\n    }\n"
           "    case 0x7fffffff {\n      %%c: i32 = const 3\n      yield %%c\n    }\n"
           "    default {\n      %%d: i32 = const 4\n      yield %%d\n    }\n  }\n  return %%r\n}\n");
    put(b, "func @deep(%%a: i8, %%b: i8) -> (i8) {\n"
           "  %%r: i8 = block {\n"
           "    %%c: i1 = icmp.ult %%a, %%b\n"
           "    if %%c {\n"
           "      %%d: i1 = icmp.eq %%a, %%b\n"
           "      if %%d {\n        yield\n      } else {\n        exit 2, %%b\n      }\n"
           "      yield\n    } else {\n      yield\n    }\n"
           "    yield %%a\n  }\n  return %%r\n}\n");
    put(b, "func @twice(%%a: i32, %%b: i32, $s) -> (i32, i32, st) {\n  %%s: i32 = add %%a, %%b\n  %%t: i32 = sub %%a, %%b\n  return %%s, %%t, $s\n}\n"
           "func @use_twice(%%a: i32, %%b: i32, $s) -> (i32, st) {\n"
           "  %%s: i32, %%t: i32, $s1 = call @twice(%%a, %%b, $s)\n  %%u: i32, %%v: i32, $s2 = call @twice(%%t, %%s, $s1)\n"
           "  %%w: i32 = xor %%u, %%v\n  return %%w, $s2\n}\n");
    put(b, "func @fib(%%n: i32, $s) -> (i32, st) {\n"
           "  %%two: i32 = const 2\n  %%one: i32 = const 1\n"
           "  %%small: i1 = icmp.ult %%n, %%two\n"
           "  %%r: i32, $e = if %%small {\n    yield %%n, $s\n  } else {\n"
           "    %%a: i32 = sub %%n, %%one\n    %%b: i32 = sub %%n, %%two\n"
           "    %%fa: i32, $s1 = call @fib(%%a, $s)\n    %%fb: i32, $s2 = call @fib(%%b, $s1)\n    %%t: i32 = add %%fa, %%fb\n"
           "    yield %%t, $s2\n  }\n"
           "  return %%r, $e\n}\n"
           "func @fib_small(%%n: i8, $s) -> (i32, st) {\n  %%w: i32 = zext %%n\n  %%m: i32 = const 15\n  %%k: i32 = and %%w, %%m\n"
           "  %%r: i32, $s1 = call @fib(%%k, $s)\n  return %%r, $s1\n}\n");
    put(b, "func @guard(%%a: i16, $s) -> (i16, st) {\n"
           "  %%z: i16 = const 0\n  %%neg: i1 = icmp.slt %%a, %%z\n"
           "  if %%neg {\n    trap $s code=2\n  } else {\n    yield\n  }\n"
           "  %%big: i16 = const 1000\n  %%over: i1 = icmp.sgt %%a, %%big\n"
           "  if %%over {\n    trap $s code=1\n  } else {\n    yield\n  }\n"
           "  return %%a, $s\n}\n");
    /* narrow values coming back from calls, through loop parameters and joins, then used wide */
    put(b, "func @lo8(%%a: i64, $s) -> (i8, i1, i16, st) {\n  %%x: i8 = trunc %%a\n  %%y: i1 = trunc %%a\n  %%z: i16 = trunc %%a\n"
           "  %%x2: i8 = add %%x, %%x\n  %%x2w: i16 = zext %%x2\n  %%z2: i16 = sub %%z, %%x2w\n  return %%x2, %%y, %%z2, $s\n}\n");
    put(b, "func @wide_of_calls(%%a: i64, $s) -> (i64, st) {\n"
           "  %%x: i8, %%y: i1, %%z: i16, $s1 = call @lo8(%%a, $s)\n"
           "  %%xw: i64 = zext %%x\n  %%yw: i64 = sext %%y\n  %%zw: i64 = zext %%z\n"
           "  %%t: i64 = xor %%xw, %%yw\n  %%u: i64 = add %%t, %%zw\n  %%z8: i8 = trunc %%z\n  %%k: i1 = icmp.sgt %%x, %%z8\n"
           "  %%kw: i64 = zext %%k\n  %%v: i64 = or %%u, %%kw\n  return %%v, $s1\n}\n");
    put(b, "func @narrow_loop(%%a: i8, %%n: i8) -> (i64) {\n"
           "  %%z: i8 = const 0\n  %%one: i8 = const 1\n"
           "  %%r: i8 = loop (%%x: i8 = %%a, %%i: i8 = %%n) {\n"
           "    %%d: i1 = icmp.eq %%i, %%z\n"
           "    if %%d {\n      exit 1, %%x\n    } else {\n      yield\n    }\n"
           "    %%x2: i8 = add %%x, %%a\n    %%x3: i8 = add %%x2, %%x2\n    %%i2: i8 = sub %%i, %%one\n"
           "    %%c: i1 = icmp.ugt %%x3, %%a\n"
           "    %%x4: i8 = if %%c {\n      %%q: i8 = sub %%x3, %%one\n      yield %%q\n    } else {\n      yield %%x3\n    }\n"
           "    next %%x4, %%i2\n  }\n"
           "  %%w: i64 = zext %%r\n  return %%w\n}\n");
    /* one value passed twice: to a call, by a return, by next and by exit */
    put(b, "func @twice_same(%%a: i32, $s) -> (i32, i32, st) {\n"
           "  %%s: i32, %%t: i32, $s1 = call @twice(%%a, %%a, $s)\n  return %%t, %%t, $s1\n}\n");
    put(b, "func @loop_same(%%a: i16) -> (i16, i16) {\n"
           "  %%z: i16 = const 0\n  %%one: i16 = const 1\n"
           "  %%r: i16, %%q: i16 = loop (%%x: i16 = %%a, %%y: i16 = %%a) {\n"
           "    %%d: i1 = icmp.eq %%x, %%z\n"
           "    if %%d {\n      exit 1, %%y, %%y\n    } else {\n      yield\n    }\n"
           "    %%x2: i16 = shr.u %%x, %%one\n    %%y2: i16 = add %%y, %%x\n    next %%x2, %%x2\n  }\n"
           "  return %%r, %%q\n}\n");
    /* parameters passed round each loop: a cycle of three and a swap of two (parallel moves) */
    put(b, "func @rotate_loop(%%a: i64, %%b: i64, %%c: i64, %%e: i32, %%f: i32, %%n: i8) -> (i64, i64, i64, i32, i32) {\n"
           "  %%z: i8 = const 0\n  %%one: i8 = const 1\n"
           "  %%r: i64, %%s: i64, %%t: i64, %%p: i32, %%q: i32 = loop (%%x: i64 = %%a, %%y: i64 = %%b, %%w: i64 = %%c, %%u: i32 = %%e, %%v: i32 = %%f, %%i: i8 = %%n) {\n"
           "    %%d: i1 = icmp.eq %%i, %%z\n"
           "    if %%d {\n      exit 1, %%x, %%y, %%w, %%u, %%v\n    } else {\n      yield\n    }\n"
           "    %%i2: i8 = sub %%i, %%one\n    next %%y, %%w, %%x, %%v, %%u, %%i2\n  }\n"
           "  return %%r, %%s, %%t, %%p, %%q\n}\n");
    /* memory: every width, unaligned, through an argument and a data symbol */
    for (unsigned t = 1; t < 5; t++) {
        const char *ty = ints[t];
        put(b, "func @ldst_%s(%%p: ptr, %%v: %s, $s) -> (%s, %s, st) {\n"
               "  %%three: i64 = const 3\n  %%q: ptr = ptradd %%p, %%three\n"
               "  $a = store %%q, %%v, $s align=1\n"
               "  %%x: %s, $b = load %%p, $a align=1\n  %%y: %s, $c = load %%q, $b align=1\n"
               "  %%h: ptr = symaddr @h\n  %%h5: ptr = ptradd %%h, %%three\n  $d = store %%h5, %%x, $c align=1\n"
               "  return %%x, %%y, $d\n}\n", ty, ty, ty, ty, ty, ty);
    }
    put(b, "func @data_rw(%%v: i32, $s) -> (i64, st) {\n"
           "  %%g: ptr = symaddr @g\n  %%x: i64, $a = load %%g, $s align=8\n"
           "  %%w: i64 = zext %%v\n  %%y: i64 = add %%x, %%w\n  $b = store %%g, %%y, $a align=8\n"
           "  return %%y, $b\n}\n");
    /* slots start zero-filled: small, large (filled by a call), and once per loop round */
    put(b, "func @slot_small(%%v: i32, $s) -> (i64, i64, st) {\n"
           "  %%p: ptr, $a = slot $s size=40 align=8\n  %%four: i64 = const 4\n  %%q: ptr = ptradd %%p, %%four\n"
           "  $b = store %%q, %%v, $a align=4\n  %%x: i64, $c = load %%p, $b align=8\n"
           "  %%k: i64 = const 33\n  %%r: ptr = ptradd %%p, %%k\n  %%y: i16, $d = load %%r, $c align=1\n"
           "  %%yw: i64 = zext %%y\n  return %%x, %%yw, $d\n}\n");
    put(b, "func @slot_big(%%v: i8, $s) -> (i64, st) {\n"
           "  %%p: ptr, $a = slot $s size=300 align=16\n  %%k: i64 = const 299\n  %%q: ptr = ptradd %%p, %%k\n"
           "  $b = store %%q, %%v, $a align=1\n  %%m: i64 = const 292\n  %%r: ptr = ptradd %%p, %%m\n"
           "  %%x: i64, $c = load %%r, $b align=4\n  return %%x, $c\n}\n");
    put(b, "func @slot_rounds(%%n: i8, $s) -> (i64, st) {\n"
           "  %%z: i8 = const 0\n  %%one: i8 = const 1\n  %%z64: i64 = const 0\n"
           "  %%r: i64, $e = loop (%%i: i8 = %%n, %%acc: i64 = %%z64, $t = $s) {\n"
           "    %%d: i1 = icmp.eq %%i, %%z\n"
           "    if %%d {\n      exit 1, %%acc, $t\n    } else {\n      yield\n    }\n"
           "    %%p: ptr, $a = slot $t size=8 align=8\n  %%x: i64, $b = load %%p, $a align=8\n"
           "    %%acc2: i64 = add %%acc, %%x\n    %%w: i64 = zext %%i\n    $c = store %%p, %%w, $b align=8\n"
           "    %%i2: i8 = sub %%i, %%one\n    next %%i2, %%acc2, $c\n  }\n"
           "  return %%r, $e\n}\n");
    put(b, "func @copy_set(%%p: ptr, %%n: i8, $s) -> (i64, st) {\n"
           "  %%src: ptr = symaddr @bytes\n  %%w: i64 = zext %%n\n  %%m15: i64 = const 15\n  %%len: i64 = and %%w, %%m15\n"
           "  $a = memcpy %%p, %%src, %%len, $s\n"
           "  %%k: i64 = const 16\n  %%q: ptr = ptradd %%p, %%k\n  $b = memset %%q, %%n, %%len, $a\n"
           "  %%x: i64, $c = load %%p, $b align=1\n  return %%x, $c\n}\n");
    put(b, "func @inc(%%x: i64, $s) -> (i64, st) {\n  %%one: i64 = const 1\n  %%y: i64 = add %%x, %%one\n  return %%y, $s\n}\n"
           "func @dbl(%%x: i64, $s) -> (i64, st) {\n  %%y: i64 = add %%x, %%x\n  return %%y, $s\n}\n"
           "func @indirect(%%x: i64, %%c: i1, $s) -> (i64, st) {\n"
           "  %%f: ptr = symaddr @inc\n  %%d: ptr = symaddr @dbl\n  %%t: ptr = select %%c, %%f, %%d\n"
           "  %%r: i64, $b = calli %%t(%%x, $s)\n  return %%r, $b\n}\n");
    put(b, "func @ptr_cmp(%%c: i1) -> (i1) {\n"
           "  %%g: ptr = symaddr @g\n  %%h: ptr = symaddr @h\n  %%t: ptr = select %%c, %%g, %%h\n"
           "  %%e: i1 = icmp.eq %%t, %%g\n  return %%e\n}\n");
    /* frames: slots aligned past 16 (their addresses' low bits, through memory, are the same
     * in every layout), with a call between; frames around a page, which drop rsp a page at a
     * time; one far over a page, written at its low end */
    put(b, "func @over_aligned(%%v: i64, $s) -> (i64, i64, st) {\n"
           "  %%p: ptr, $a = slot $s size=8 align=64\n  %%q: ptr, $b = slot $a size=8 align=8\n"
           "  %%r: ptr, $c = slot $b size=24 align=256\n  %%w: ptr, $d = slot $c size=8 align=4096\n"
           "  $e = store %%p, %%v, $d align=8\n  %%y: i64, $f = call @dbl(%%v, $e)\n"
           "  $g = store %%q, %%p, $f align=8\n  %%pa: i64, $h = load %%q, $g align=8\n"
           "  $i = store %%q, %%r, $h align=8\n  %%ra: i64, $j = load %%q, $i align=8\n"
           "  $k = store %%q, %%w, $j align=8\n  %%wa: i64, $l = load %%q, $k align=8\n"
           "  %%m63: i64 = const 63\n  %%m255: i64 = const 255\n  %%m4095: i64 = const 4095\n"
           "  %%x1: i64 = and %%pa, %%m63\n  %%x2: i64 = and %%ra, %%m255\n  %%x3: i64 = and %%wa, %%m4095\n"
           "  %%x4: i64 = or %%x1, %%x2\n  %%x5: i64 = or %%x4, %%x3\n  %%back: i64, $m = load %%p, $l align=8\n"
           "  %%sum: i64 = add %%back, %%y\n  %%out: i64 = or %%sum, %%x5\n  return %%out, %%x5, $m\n}\n");
    /* arguments past the sixth, on the stack: each weighed differently (a swap shows), some
     * narrow; a call of seven before one of ten (the outgoing area grows); a recursion; calli */
    put(b, "func @args10(%%a1: i64, %%a2: i64, %%a3: i64, %%a4: i64, %%a5: i64, %%a6: i64, %%a7: i64, %%a8: i8, %%a9: i64, %%a10: i16, $s) -> (i64, st) {\n"
           "  %%c2: i64 = const 2\n  %%c3: i64 = const 3\n  %%c5: i64 = const 5\n  %%c7: i64 = const 7\n"
           "  %%w8: i64 = zext %%a8\n  %%w10: i64 = zext %%a10\n"
           "  %%m8: i64 = mul %%w8, %%c2\n  %%m9: i64 = mul %%a9, %%c3\n  %%m10: i64 = mul %%w10, %%c5\n  %%m1: i64 = mul %%a1, %%c7\n"
           "  %%t1: i64 = sub %%a7, %%m8\n  %%t2: i64 = add %%t1, %%m9\n  %%t3: i64 = sub %%t2, %%m10\n"
           "  %%t4: i64 = add %%t3, %%m1\n  %%t5: i64 = sub %%t4, %%a6\n  %%t6: i64 = xor %%t5, %%a2\n"
           "  return %%t6, $s\n}\n");
    put(b, "func @args7(%%a1: i64, %%a2: i64, %%a3: i64, %%a4: i64, %%a5: i64, %%a6: i64, %%a7: i64, $s) -> (i64, st) {\n"
           "  %%c9: i64 = const 9\n  %%m: i64 = mul %%a7, %%c9\n  %%r: i64 = sub %%m, %%a1\n  return %%r, $s\n}\n");
    put(b, "func @args9_calls(%%b1: i64, %%b2: i64, %%b3: i64, %%b4: i64, %%b5: i64, %%b6: i64, %%b7: i64, %%b8: i64, %%b9: i64, $s) -> (i64, st) {\n"
           "  %%x: i64, $a = call @args7(%%b2, %%b3, %%b4, %%b5, %%b6, %%b7, %%b9, $s)\n"
           "  %%n8: i8 = trunc %%b8\n  %%n1: i16 = trunc %%b1\n"
           "  %%y: i64, $c = call @args10(%%b9, %%b8, %%b7, %%b6, %%b5, %%b4, %%b3, %%n8, %%x, %%n1, $a)\n"
           "  %%r: i64 = add %%x, %%y\n  return %%r, $c\n}\n");
    put(b, "func @args_rec(%%n: i8, %%a: i64, %%b: i64, %%c: i64, %%d: i64, %%e: i64, %%f: i64, %%g: i64, $s) -> (i64, st) {\n"
           "  %%z: i8 = const 0\n  %%one: i8 = const 1\n  %%done: i1 = icmp.eq %%n, %%z\n"
           "  if %%done {\n    %%c3: i64 = const 3\n    %%m: i64 = mul %%g, %%c3\n    %%r0: i64 = sub %%m, %%f\n    return %%r0, $s\n  } else {\n    yield\n  }\n"
           "  %%n2: i8 = sub %%n, %%one\n  %%k: i64 = const 1\n  %%a2: i64 = add %%a, %%k\n"
           "  %%r: i64, $t = call @args_rec(%%n2, %%g, %%a2, %%b, %%c, %%d, %%e, %%f, $s)\n  return %%r, $t\n}\n");
    put(b, "func @args_calli(%%v: i64, %%c: i1, $s) -> (i64, st) {\n"
           "  %%f: ptr = symaddr @args7\n  %%one: i64 = const 1\n  %%w: i64 = add %%v, %%one\n"
           "  %%r: i64, $t = calli %%f(%%v, %%w, %%v, %%w, %%v, %%w, %%w, $s)\n  return %%r, $t\n}\n");
    put(b, "func @args_frame(%%a1: i64, %%a2: i64, %%a3: i64, %%a4: i64, %%a5: i64, %%a6: i64, %%a7: i64, %%a8: i64, $s) -> (i64, i64, st) {\n"
           "  %%p: ptr, $a = slot $s size=8 align=64\n  %%q: ptr, $b = slot $a size=5000 align=16\n"
           "  %%t: ptr, $c = slot $b size=8 align=8\n  $d = store %%p, %%a8, $c align=8\n"
           "  %%n8: i8 = trunc %%a7\n  %%n1: i16 = trunc %%a1\n"
           "  %%y: i64, $e = call @args10(%%a8, %%a7, %%a6, %%a5, %%a4, %%a3, %%a2, %%n8, %%a1, %%n1, $d)\n"
           "  $f = store %%t, %%p, $e align=8\n  %%pa: i64, $g = load %%t, $f align=8\n  %%m63: i64 = const 63\n"
           "  %%al: i64 = and %%pa, %%m63\n  %%back: i64, $h = load %%p, $g align=8\n  %%r: i64 = add %%y, %%back\n"
           "  return %%r, %%al, $h\n}\n");
    /* a slot aligned to 16 beside one aligned to 64 (rbx saved: an odd number of saves); twice,
     * so that one copy is allocated with the callee-saved registers first and one without */
    for (unsigned k = 0; k < 2; k++)
        put(b, "func @mixed_align_%u(%%v: i64, $s) -> (i64, st) {\n"
               "  %%p: ptr, $a = slot $s size=16 align=16\n  %%q: ptr, $b = slot $a size=8 align=64\n"
               "  %%t: ptr, $c = slot $b size=8 align=8\n  $d = store %%q, %%v, $c align=8\n"
               "  $e = store %%t, %%p, $d align=8\n  %%pa: i64, $f = load %%t, $e align=8\n"
               "  %%m15: i64 = const 15\n  %%x: i64 = and %%pa, %%m15\n  %%y: i64, $g = load %%q, $f align=8\n"
               "  %%z: i64 = add %%x, %%y\n  return %%z, $g\n}\n", k);
    for (unsigned k = 0; k < 6; k++) {
        static const unsigned sizes[] = {2032, 2048, 4064, 4088, 4096, 4104};
        put(b, "func @page_%u(%%v: i64, $s) -> (i64, st) {\n"
               "  %%p: ptr, $a = slot $s size=%u align=16\n  %%y: i64, $b = call @dbl(%%v, $a)\n"
               "  %%o: i64 = const %u\n  %%q: ptr = ptradd %%p, %%o\n  $c = store %%q, %%y, $b align=8\n"
               "  %%x: i64, $d = load %%q, $c align=8\n  return %%x, $d\n}\n", sizes[k], sizes[k], sizes[k] - 8);
    }
    put(b, "func @big_frame(%%v: i64, $s) -> (i64, st) {\n"
           "  %%p: ptr, $a = slot $s size=20000 align=16\n  $b = store %%p, %%v, $a align=8\n"
           "  %%o: i64 = const 19992\n  %%q: ptr = ptradd %%p, %%o\n  %%x: i64, $c = load %%q, $b align=8\n"
           "  %%y: i64, $d = load %%p, $c align=8\n  %%z: i64 = add %%x, %%y\n  return %%z, $d\n}\n");
    /* an address stored in memory: the two layouts disagree, so it is counted, not compared */
    put(b, "func @addr_stored($s) -> (i64, st) {\n"
           "  %%g: ptr = symaddr @g\n  %%h: ptr = symaddr @h\n  $a = store %%h, %%g, $s align=8\n"
           "  %%z: i64 = const 0\n  return %%z, $a\n}\n");
    /* no exit reaches the code after these: it must not be lowered (M-IR takes no unreachable block) */
    put(b, "func @both_return(%%a: i32) -> (i32) {\n"
           "  %%z: i32 = const 0\n  %%neg: i1 = icmp.slt %%a, %%z\n"
           "  if %%neg {\n    %%m: i32 = sub %%z, %%a\n    return %%m\n  } else {\n    return %%a\n  }\n"
           "  %%dead: i32 = add %%a, %%a\n  return %%dead\n}\n");
    put(b, "func @find(%%n: i64) -> (i64) {\n"
           "  %%one: i64 = const 1\n  %%seven: i64 = const 7\n"
           "  %%r: i64 = loop (%%i: i64 = %%n) {\n"
           "    %%m: i64 = and %%i, %%seven\n    %%z: i64 = const 0\n    %%hit: i1 = icmp.eq %%m, %%z\n"
           "    if %%hit {\n      return %%i\n    } else {\n      yield\n    }\n"
           "    %%i2: i64 = add %%i, %%one\n    next %%i2\n  }\n"
           "  return %%r\n}\n");
    put(b, "func @count_down(%%n: i8, %%acc: i32, $s) -> (i32, st) {\n"
           "  %%z: i8 = const 0\n  %%done: i1 = icmp.eq %%n, %%z\n"
           "  if %%done {\n    return %%acc, $s\n  } else {\n    yield\n  }\n"
           "  %%one: i8 = const 1\n  %%m: i8 = sub %%n, %%one\n  %%w: i32 = zext %%n\n  %%a2: i32 = add %%acc, %%w\n"
           "  tailcall @count_down(%%m, %%a2, $s)\n}\n");
}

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
    s[len] = '\0'; /* len < cap: room for it; the text may be read as a string */
    *n = len;
    return s;
}

/* What is written in this file. */
static void test_written(void) {
    test_critical_check();
    test_trap_records();
    test_extern_calls();
    test_export_calls();
    test_sysv_abi();
    test_preserve_none();
    test_tail_room();
    buf b = {0};
    written_module(&b);
    const char *dump = getenv("LOWER_TEST_DUMP"); /* a file to write the module to */
    if (dump) {
        FILE *df = fopen(dump, "wb");
        CHECK(df != nullptr && fwrite(b.s, 1, b.len, df) == b.len);
        if (df) fclose(df);
    }
    check_module("(written here)", b.s, b.len, true);
    CHECK(T.long_tails > 0); /* @tail_deep: more tail calls in a row than the simulator's call depth, compared */
    free(b.s);
    /* the conversions again, each on every edge of its own */
    buf cv = {0};
    put(&cv, "gir 1 ptrbits=64\n");
    for (unsigned t = 0; t < 2; t++)
        for (unsigned u = 0; u < 6; u++)
            for (unsigned sg = 0; sg < 2; sg++) {
                const char *ty = t ? "f64" : "f32", *it = ints[u], *s = sg ? "s" : "u";
                put(&cv, "func @fcvt_%s_%s_%s(%%a: %s, $s) -> (%s, st) {\n  %%r: %s, $t = fcvt.%s %%a, $s\n  return %%r, $t\n}\n", s, ty,
                    it, ty, it, it, s);
                put(&cv, "func @fcvt_nt_%s_%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = fcvt.%s.nt %%a\n  return %%r\n}\n", s, ty, it, ty, it, it,
                    s);
                put(&cv, "func @itof_%s_%s_%s(%%a: %s) -> (%s) {\n  %%r: %s = itof.%s %%a\n  return %%r\n}\n", s, it, ty, it, ty, ty, s);
            }
    make_edges();
    edge_mode = true;
    long cmp0 = T.compared;
    check_module("(conversions)", cv.s, cv.len, true);
    edge_mode = false;
    printf("lower_test: conversions on their edges: %ld cases compared\n", T.compared - cmp0);
    free(cv.s);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--isel") == 0) {
        lower_flags = L_F_ISEL | L_F_LAYOUT;
        argc--;
        argv++;
    }
    /* --only: the files named and nothing else (the lanes, beside the rest at the same time) */
    bool only = argc > 1 && strcmp(argv[1], "--only") == 0;
    if (only) argc--, argv++;
    else test_written();
    /* --gen N: N generated modules of integers only, each function lowered and compared;
     * --gen-mixed N: N generated modules of everything, refused only for the known reasons;
     * --gen-wide N: like --gen, with up to ten parameters (arguments on the stack);
     * --gen-lanes N: like --gen-mixed, with 128-bit lanes;
     * --gen-float N: N generated modules of integers up to 64 bits and floats */
    int first_file = 1;
    while (first_file + 1 < argc && strncmp(argv[first_file], "--gen", 5) == 0) {
        bool mixed = strcmp(argv[first_file], "--gen-mixed") == 0, wide = strcmp(argv[first_file], "--gen-wide") == 0;
        bool flt = strcmp(argv[first_file], "--gen-float") == 0;
        bool ln = strcmp(argv[first_file], "--gen-lanes") == 0; /* everything, and lanes */
        unsigned long nmod = strtoul(argv[first_file + 1], nullptr, 10);
        for (unsigned long seed = 1; seed <= nmod; seed++) {
            g_mod g;
            g_gen_opts o = {.ptr_bits = 64, .ints_only = mixed || flt || ln ? 0 : 1, .floats = flt, .lanes = ln, .max_params = wide ? 10 : 0,
                            .max_results = wide ? 10 : 0};
            char name[64];
            snprintf(name, sizeof name, "(generated%s, seed %lu)", ln ? ", lanes" : mixed ? ", mixed" : wide ? ", wide" : flt ? ", floats" : "", seed);
            if (g_gen_mod(&g, seed, &o, nullptr) == G_OK) check_gmod(name, &g, false, true);
            else CHECK(false);
            g_mod_free(&g);
        }
        first_file += 2;
    }
    for (int i = first_file; i < argc; i++) {
        size_t n;
        char *s = read_file(argv[i], &n);
        CHECK(s != nullptr);
        if (!s) continue;
        check_module(argv[i], s, n, false);
        free(s);
    }
    printf("lower_test: %ld functions, %ld lowered (%ld of them not run: arguments not tried yet), %ld refused; %ld cases: %ld compared, %ld address-dependent, %ld skipped, "
           "%ld calling a refused function, %ld past the simulator's call depth\n",
           T.funcs, T.lowered, T.not_run, T.refused, T.cases, T.compared, T.addr_dep, T.skipped, T.callee_refused, T.too_deep);
    for (unsigned i = 0; i < T.nreasons; i++) printf("lower_test:   refused %ld: %s\n", T.nreason[i], T.reasons[i]);
    /* every row of the operation table: lowered and run, or left out for a reason of its own */
    for (unsigned op = 0; op < G_OP_COUNT; op++) {
        const char *why = l_x64_unlowered(op);
        bool lanes = op >= G_VICMP && op <= G_SHUFFLE; /* run with --only tests/golden/lanes.gir */
        /* the routines of these two are text, which the simulator does not run: tests/context_test.sh does */
        const bool text = op == G_NEWCTX || op == G_SWAPCTX;
        bool fine = text ? !why : why ? expected_reason(why) : covered[op] || lanes != only;
        CHECK(fine);
        if (!fine)
            fprintf(stderr, "lower_test: '%s' is %s\n", g_op_name((g_op)op), why ? "left out without a known reason" : "lowered but never run");
    }
    printf("lower_test: liveness checked by paths in %ld functions\n", T.live_checked);
    printf("lower_test: %ld functions allocated (spill everything), checked, and run after allocation in %ld cases; %ld not allocated\n",
           T.allocated, T.compared_after, T.alloc_refused);
    printf("lower_test: %ld functions framed, their frame notes checked instruction by instruction; %ld instructions with a source location kept\n",
           T.framed, T.locs);
    if (T.laid) printf("lower_test: %ld framed functions laid out, their block order checked, and run so\n", T.laid);
    if (T.breaks_refused + T.breaks_accepted)
        printf("lower_test: allocations broken one step: %ld refused by the checker, %ld accepted and still agreeing with g_run\n",
               T.breaks_refused, T.breaks_accepted);
    printf("lower_test: %ld functions allocated by linear scan, checked, and run after it in %ld cases; %ld values, "
           "%ld spill slots; instructions inserted %ld (spill everything: %ld)\n",
           T.scanned, T.compared_scan, T.in_regs, T.spilled, T.moves_scan, T.moves_spill);
    if (T.scan_breaks_refused + T.scan_breaks_accepted)
        printf("lower_test: linear-scan allocations broken one step: %ld refused by the checker, %ld accepted and still agreeing "
               "with g_run\n", T.scan_breaks_refused, T.scan_breaks_accepted);
    printf("lower_test: %ld checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
