/* m_sim.c - the M-IR simulator for the x86-64 target (see m_sim.h). The meaning of each row
 * follows the Intel SDM, volume 2. */
#include "m_sim.h"

#include <string.h>

typedef unsigned _BitInt(128) u128;
typedef signed _BitInt(128) s128;

/* ---- operands ------------------------------------------------------------------------------ */

typedef struct {
    m_simstate *s;
    const m_inst *in;
    const m_instdesc *d;
    m_simstop stop;
} ctx;

static bool fail(ctx *c, m_simstop st, const char *why) {
    if (c->stop == M_SIM_NEXT) {
        c->stop = st;
        c->s->why = why;
    }
    return false;
}

static uint64_t mask(unsigned w) { return w >= 8 ? ~0ull : (1ull << (8 * w)) - 1; }
static uint64_t sbit(unsigned w) { return 1ull << (8 * w - 1); }
static int64_t sext(uint64_t v, unsigned w) {
    unsigned sh = 64 - 8 * w;
    return w >= 8 ? (int64_t)v : (int64_t)(v << sh) >> sh;
}

static const m_opnd *op(ctx *c, uint32_t k) { return m_func_opnd(c->s->f, c->in->ops + k); }

static m_simval *slot_of(ctx *c, const m_opnd *x) {
    if (x->phys) return x->reg < T_NPREGS ? &c->s->p[x->reg] : nullptr;
    return x->reg < c->s->f->vregs.len ? &c->s->v[x->reg] : nullptr;
}

/* The full value of a register operand (no definedness check). */
static bool regval(ctx *c, uint32_t k, m_simval *out) {
    const m_opnd *x = op(c, k);
    m_simval *p = x->kind == M_OK_REG ? slot_of(c, x) : nullptr;
    if (!p) return fail(c, M_SIM_UNSUPPORTED, "not a register");
    *out = *p;
    return true;
}

static bool reg64(ctx *c, uint32_t r, bool phys, uint64_t *out) {
    m_simval *p = phys ? (r < T_NPREGS ? &c->s->p[r] : nullptr) : (r < c->s->f->vregs.len ? &c->s->v[r] : nullptr);
    if (!p) return fail(c, M_SIM_UNSUPPORTED, "a register out of range");
    if (p->d != ~0ull) return fail(c, M_SIM_UNDEF, "an address register with undefined bits");
    *out = p->v;
    return true;
}

static bool address(ctx *c, uint32_t mi, uint64_t *out) {
    const m_func *f = c->s->f;
    if (mi >= f->mems.len) return fail(c, M_SIM_UNSUPPORTED, "no such memory reference");
    const m_mem *x = m_func_mem(f, mi);
    uint64_t a = (uint64_t)(int64_t)x->disp, t;
    if (x->base != M_NONE) {
        if (!reg64(c, x->base, x->base_phys, &t)) return false;
        a += t;
    }
    if (x->index != M_NONE) {
        if (!reg64(c, x->index, x->index_phys, &t)) return false;
        a += t * x->scale;
    }
    if (x->sym != M_NONE) {
        if (!c->s->symaddr) return fail(c, M_SIM_UNSUPPORTED, "a symbol with no address");
        a += c->s->symaddr(c->s->ctx, x->sym);
    }
    if (x->slot != M_NONE) {
        if (!c->s->slotaddr) return fail(c, M_SIM_UNSUPPORTED, "a slot with no address");
        a += c->s->slotaddr(c->s->ctx, x->slot);
    }
    *out = a;
    return true;
}

/* Operand k read at width w (bytes): its low w bytes must be defined. */
static bool rd(ctx *c, uint32_t k, unsigned w, uint64_t *out) {
    if (k >= c->in->nops) return fail(c, M_SIM_UNSUPPORTED, "missing operand");
    const m_opnd *x = op(c, k);
    switch (x->kind) {
    case M_OK_REG: {
        m_simval *p = slot_of(c, x);
        if (!p) return fail(c, M_SIM_UNSUPPORTED, "a register out of range");
        if ((p->d & mask(w)) != mask(w)) return fail(c, M_SIM_UNDEF, "reads a register whose bits are not defined");
        *out = p->v & mask(w);
        return true;
    }
    case M_OK_IMM: *out = (uint64_t)x->imm & mask(w); return true;
    case M_OK_MEM: {
        uint64_t a, d = ~0ull;
        if (!address(c, x->reg, &a)) return false;
        if (c->s->load_d ? !c->s->load_d(c->s->ctx, a, w, out, &d) : (!c->s->load || !c->s->load(c->s->ctx, a, w, out)))
            return fail(c, M_SIM_MEMORY, "a load was refused");
        if ((d & mask(w)) != mask(w)) return fail(c, M_SIM_UNDEF, "reads memory whose bits are not defined");
        *out &= mask(w);
        return true;
    }
    default: return fail(c, M_SIM_UNSUPPORTED, "an operand kind that holds no integer");
    }
}

/* Operand k read whole (8 bytes) with its defined bits, for the copies that carry them. */
static bool rd_raw(ctx *c, uint32_t k, m_simval *out) {
    if (k >= c->in->nops) return fail(c, M_SIM_UNSUPPORTED, "missing operand");
    const m_opnd *x = op(c, k);
    if (x->kind == M_OK_REG) return regval(c, k, out);
    if (x->kind != M_OK_MEM) return fail(c, M_SIM_UNSUPPORTED, "an operand kind that holds no integer");
    uint64_t a, d = ~0ull;
    if (!address(c, x->reg, &a)) return false;
    if (c->s->load_d ? !c->s->load_d(c->s->ctx, a, 8, &out->v, &d) : (!c->s->load || !c->s->load(c->s->ctx, a, 8, &out->v)))
        return fail(c, M_SIM_MEMORY, "a load was refused");
    if (!c->s->load_d && d != ~0ull) d = ~0ull;
    out->d = d;
    return true;
}

/* The value a def at position k lands on, for the bits a narrow write keeps. */
static m_simval old_of(ctx *c, uint32_t k, const m_opnd *x) {
    if (x->phys) return x->reg < T_NPREGS ? c->s->p[x->reg] : (m_simval){0, 0, 0, 0};
    unsigned ru = x->cons == M_C_REUSE ? x->reuse : k < c->d->nops ? c->d->ops[k].reuse : M_P_NONE;
    m_simval v = {0};
    if (ru != M_P_NONE && ru < c->in->nops) (void)regval(c, ru, &v);
    return v;
}

/* Results are written after every read of the instruction (see m_sim_inst). */
typedef struct {
    uint32_t k;
    unsigned w;
    uint64_t v;
    bool undef; /* the low w bytes are not defined (bsf/bsr of 0) */
    bool carry; /* an 8-byte copy: d says which bits are defined */
    uint64_t d;
    bool keep;  /* a scalar SSE write of 4 bytes: the register's bits above them stay */
} wr;

static bool put(ctx *c, const wr *x) {
    const m_opnd *o = op(c, x->k);
    if (o->kind == M_OK_MEM) {
        uint64_t a;
        if (!address(c, o->reg, &a)) return false;
        uint64_t d = x->carry ? x->d : ~0ull;
        if (!c->s->store_d && d != ~0ull) return fail(c, M_SIM_UNDEF, "stores bits that are not defined");
        if (c->s->store_d ? !c->s->store_d(c->s->ctx, a, x->w, x->v & mask(x->w), d & mask(x->w))
                          : (!c->s->store || !c->s->store(c->s->ctx, a, x->w, x->v & mask(x->w))))
            return fail(c, M_SIM_MEMORY, "a store was refused");
        return true;
    }
    if (o->kind != M_OK_REG) return fail(c, M_SIM_UNSUPPORTED, "a def that is no register or memory");
    m_simval *p = slot_of(c, o);
    if (!p) return fail(c, M_SIM_UNSUPPORTED, "a register out of range");
    m_simval nv = {0};
    if (x->carry) {
        nv.v = x->v;
        nv.d = x->d;
    } else if (x->w >= 4 && !x->keep) { /* a 32-bit write clears the upper half */
        nv.v = x->v & mask(x->w);
        nv.d = x->undef ? 0 : ~0ull;
    } else {
        m_simval old = old_of(c, x->k, o);
        uint64_t m = mask(x->w);
        nv.v = (old.v & ~m) | (x->v & m);
        nv.d = (old.d & ~m) | (x->undef ? 0 : m);
    }
    *p = nv;
    return true;
}

/* ---- flags --------------------------------------------------------------------------------- */

static uint64_t parity(uint64_t r) {
    unsigned b = (unsigned)(r & 0xff);
    b ^= b >> 4;
    b ^= b >> 2;
    b ^= b >> 1;
    return (b & 1) ? 0 : T_PF;
}
static uint64_t zsp(uint64_t r, unsigned w) {
    r &= mask(w);
    return (r == 0 ? T_ZF : 0) | ((r & sbit(w)) ? T_SF : 0) | parity(r);
}
static uint64_t add_flags(uint64_t a, uint64_t b, uint64_t cin, uint64_t r, unsigned w) {
    uint64_t m = mask(w);
    a &= m;
    b &= m;
    r &= m;
    bool cf = w >= 8 ? (a + b < a) || (a + b + cin < a + b) : a + b + cin > m;
    bool of = ((a ^ r) & (b ^ r) & sbit(w)) != 0;
    return zsp(r, w) | (cf ? T_CF : 0) | (of ? T_OF : 0) | (((a ^ b ^ r) & 0x10) ? T_AF : 0);
}
static uint64_t sub_flags(uint64_t a, uint64_t b, uint64_t bin, uint64_t r, unsigned w) {
    uint64_t m = mask(w);
    a &= m;
    b &= m;
    r &= m;
    bool cf = a < b || (bin && a == b);
    bool of = ((a ^ b) & (a ^ r) & sbit(w)) != 0;
    return zsp(r, w) | (cf ? T_CF : 0) | (of ? T_OF : 0) | (((a ^ b ^ r) & 0x10) ? T_AF : 0);
}

bool m_sim_cc(unsigned cc, uint64_t f) {
    bool cf = f & T_CF, pf = f & T_PF, zf = f & T_ZF, sf = f & T_SF, of = f & T_OF;
    bool r;
    switch (cc >> 1) {
    case 0: r = of; break;
    case 1: r = cf; break;
    case 2: r = zf; break;
    case 3: r = cf || zf; break;
    case 4: r = sf; break;
    case 5: r = pf; break;
    case 6: r = sf != of; break;
    default: r = zf || sf != of; break;
    }
    return (cc & 1) ? !r : r;
}

static const struct { uint64_t t, r; } fmap[] = {
    {T_CF, 1u << 0}, {T_PF, 1u << 2}, {T_AF, 1u << 4}, {T_ZF, 1u << 6}, {T_SF, 1u << 7}, {T_OF, 1u << 11}};
uint64_t m_sim_rflags(uint64_t t) {
    uint64_t r = 0;
    for (unsigned i = 0; i < 6; i++)
        if (t & fmap[i].t) r |= fmap[i].r;
    return r;
}
uint64_t m_sim_tflags(uint64_t rf) {
    uint64_t t = 0;
    for (unsigned i = 0; i < 6; i++)
        if (rf & fmap[i].r) t |= fmap[i].t;
    return t;
}

/* The flags a reading instruction sees: its flags operand, which must define what it needs.
 * x86 has one flags register, so the machine's flags must still hold those bits: anything
 * that clobbered them since the flags value was written (a selected instruction, a move the
 * allocator put in) stops the run. */
static bool flags_in(ctx *c, uint64_t need, uint64_t *out) {
    for (uint32_t k = 0; k < c->in->nops; k++) {
        const m_opnd *x = op(c, k);
        if (x->kind != M_OK_FLAGS || x->role != M_USE) continue;
        m_simval *p = x->reg < c->s->f->vregs.len ? &c->s->v[x->reg] : nullptr;
        if (!p) return fail(c, M_SIM_UNSUPPORTED, "a flags value out of range");
        if ((p->d & need) != need) return fail(c, M_SIM_UNDEF, "reads flag bits that are not defined");
        if ((c->s->fdef & need) != need || ((c->s->flags ^ p->v) & need))
            return fail(c, M_SIM_UNDEF, "the flags were changed after the flags value was written");
        *out = p->v;
        return true;
    }
    return fail(c, M_SIM_UNSUPPORTED, "a flags reader without a flags value");
}

/* ---- floating point, as SSE does it -------------------------------------------------------- */

/* w is 4 (f32) or 8 (f64); a value is its bits. */
static uint64_t fsign(unsigned w) { return w == 4 ? 0x80000000ull : 0x8000000000000000ull; }
static uint64_t fquiet(unsigned w) { return w == 4 ? 0x00400000ull : 0x0008000000000000ull; }
static bool fnan(uint64_t x, unsigned w) {
    return w == 4 ? (x & 0x7fffffff) > 0x7f800000 : (x & 0x7fffffffffffffffull) > 0x7ff0000000000000ull;
}
/* the default NaN an invalid operation gives: negative, quiet, no payload */
static uint64_t fdefault(unsigned w) { return w == 4 ? 0xffc00000ull : 0xfff8000000000000ull; }
static float as_f(uint64_t x) { uint32_t u = (uint32_t)x; float f; memcpy(&f, &u, 4); return f; }
static double as_d(uint64_t x) { double d; memcpy(&d, &x, 8); return d; }
static uint64_t of_f(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint64_t of_d(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static double fval(uint64_t x, unsigned w) { return w == 4 ? (double)as_f(x) : as_d(x); }
static bool fzero(uint64_t x, unsigned w) { return (x & ~fsign(w) & mask(w)) == 0; }

/* add, sub, mul, div: a NaN operand gives itself quieted, the first operand's before the
 * second's; an invalid operation gives the default NaN */
static uint64_t farith(unsigned op, uint64_t a, uint64_t b, unsigned w) {
    if (fnan(a, w)) return a | fquiet(w);
    if (fnan(b, w)) return b | fquiet(w);
    uint64_t r;
    if (w == 4) {
        float x = as_f(a), y = as_f(b);
        r = of_f(op == T_X64_FADD ? x + y : op == T_X64_FSUB ? x - y : op == T_X64_FMUL ? x * y : x / y);
    } else {
        double x = as_d(a), y = as_d(b);
        r = of_d(op == T_X64_FADD ? x + y : op == T_X64_FSUB ? x - y : op == T_X64_FMUL ? x * y : x / y);
    }
    return fnan(r, w) ? fdefault(w) : r;
}

/* min, max: the second operand when either is NaN or both are zeros, as it is */
static uint64_t fminmax(bool max, uint64_t a, uint64_t b, unsigned w) {
    if (fnan(a, w) || fnan(b, w) || (fzero(a, w) && fzero(b, w))) return b;
    double x = fval(a, w), y = fval(b, w);
    return (max ? x > y : x < y) ? a : b;
}

static uint64_t fsqrt_(uint64_t a, unsigned w) {
    if (fnan(a, w)) return a | fquiet(w);
    if (fzero(a, w)) return a;
    if (a & fsign(w)) return fdefault(w);
    if (a == (w == 4 ? 0x7f800000ull : 0x7ff0000000000000ull)) return a; /* +inf */
    /* a positive finite a = m * 2^e; the root of m << k, k making the exponent even and the
     * root two bits or more wider than the float, rounded to nearest, ties to even (no libm) */
    unsigned p = w == 4 ? 24 : 53, mb = p - 1;
    int bias = w == 4 ? 127 : 1023;
    uint64_t E = (a >> mb) & (w == 4 ? 0xff : 0x7ff), frac = a & ((1ull << mb) - 1);
    uint64_t m = E ? frac | (1ull << mb) : frac;
    int e = (E ? (int)E : 1) - bias - (int)mb;
    int k = 2 * (int)p + 4 - (64 - __builtin_clzll(m));
    if (k < 0) k = 0;
    if ((e - k) & 1) k++;
    u128 M = (u128)m << k, r = 0;
    for (int bit = 63; bit >= 0; bit--) { /* the root has at most 56 bits */
        u128 t = r | ((u128)1 << bit);
        if (t * t <= M) r = t;
    }
    bool exact = r * r == M;
    unsigned nb = 128 - (unsigned)__builtin_clzll((uint64_t)r) - 64, sh = nb - p;
    u128 q = r >> sh, rem = r & (((u128)1 << sh) - 1), half = (u128)1 << (sh - 1);
    if (rem > half || (rem == half && (!exact || (q & 1)))) q++;
    if (q >> p) q >>= 1, sh++;
    uint64_t be = (uint64_t)((e - k) / 2 + (int)sh + (int)mb + bias);
    return (be << mb) | ((uint64_t)q & ((1ull << mb) - 1));
}

/* cmpss / cmpsd: eq lt le unord neq nlt nle ord */
static bool fpred(unsigned p, uint64_t a, uint64_t b, unsigned w) {
    bool uno = fnan(a, w) || fnan(b, w);
    double x = fval(a, w), y = fval(b, w);
    switch (p & 7) {
    case 0: return !uno && x == y;
    case 1: return !uno && x < y;
    case 2: return !uno && x <= y;
    case 3: return uno;
    case 4: return uno || x != y;
    case 5: return uno || !(x < y);
    case 6: return uno || !(x <= y);
    default: return !uno;
    }
}

/* truncation to an integer of iw bytes; NaN and values out of range give the integer
 * indefinite, the most negative integer */
static uint64_t ftrunc_int(uint64_t a, unsigned fw, unsigned iw) {
    double x = fval(a, fw); /* exact: an f32 is an f64 too */
    bool in = iw == 4 ? x > -2147483649.0 && x < 2147483648.0 : x >= -9223372036854775808.0 && x < 9223372036854775808.0;
    if (fnan(a, fw) || !in) return sbit(iw);
    return (uint64_t)(iw == 4 ? (int64_t)(int32_t)x : (int64_t)x) & mask(iw);
}

/* f32 to f64 and back: a NaN keeps its sign and the top of its payload, quieted */
static uint64_t fwiden(uint64_t a) {
    if (fnan(a, 4)) return ((a & 0x80000000ull) << 32) | 0x7ff8000000000000ull | ((a & 0x3fffffull) << 29);
    return of_d((double)as_f(a));
}
static uint64_t fnarrow(uint64_t a) {
    if (fnan(a, 8)) return ((a >> 32) & 0x80000000ull) | 0x7fc00000ull | ((a >> 29) & 0x3fffffull);
    return of_f((float)as_d(a));
}

/* ---- 16-byte rows ------------------------------------------------------------------------- */

typedef struct {
    u128 v, d;
} vec;

static vec vec_of(m_simval s) { return (vec){((u128)s.vh << 64) | s.v, ((u128)s.dh << 64) | s.d}; }

/* Register operand k, all of it. */
static bool rdv(ctx *c, uint32_t k, vec *out) {
    m_simval s;
    if (!regval(c, k, &s)) return false;
    *out = vec_of(s);
    return true;
}

static bool putv(ctx *c, uint32_t k, vec r) {
    m_simval *p = slot_of(c, op(c, k));
    if (!p) return fail(c, M_SIM_UNSUPPORTED, "a register out of range");
    *p = (m_simval){(uint64_t)r.v, (uint64_t)r.d, (uint64_t)(r.v >> 64), (uint64_t)(r.d >> 64)};
    return true;
}

static uint64_t lane(u128 x, unsigned k, unsigned n) { return (uint64_t)(x >> (8 * n * k)) & mask(n); }
static u128 at_lane(uint64_t x, unsigned k, unsigned n) { return (u128)(x & mask(n)) << (8 * n * k); }

/* movups: whole, undefined bits travelling as such. */
static bool mov16(ctx *c) {
    vec r;
    const m_opnd *s = op(c, 1), *d = op(c, 0);
    if (s->kind == M_OK_MEM) {
        uint64_t a, v[2], df[2] = {~0ull, ~0ull};
        if (!address(c, s->reg, &a)) return false;
        for (unsigned h = 0; h < 2; h++)
            if (c->s->load_d ? !c->s->load_d(c->s->ctx, a + 8 * h, 8, &v[h], &df[h])
                             : (!c->s->load || !c->s->load(c->s->ctx, a + 8 * h, 8, &v[h])))
                return fail(c, M_SIM_MEMORY, "a load was refused");
        r = vec_of((m_simval){v[0], df[0], v[1], df[1]});
    } else if (!rdv(c, 1, &r)) {
        return false;
    }
    if (d->kind != M_OK_MEM) return putv(c, 0, r);
    uint64_t a;
    if (!address(c, d->reg, &a)) return false;
    if (!c->s->store_d && ~r.d) return fail(c, M_SIM_UNDEF, "stores bits that are not defined");
    for (unsigned h = 0; h < 2; h++) {
        uint64_t v = lane(r.v, h, 8), df = lane(r.d, h, 8);
        if (c->s->store_d ? !c->s->store_d(c->s->ctx, a + 8 * h, 8, v, df) : (!c->s->store || !c->s->store(c->s->ctx, a + 8 * h, 8, v)))
            return fail(c, M_SIM_MEMORY, "a store was refused");
    }
    return true;
}

/* One lane of n bytes of a lane-by-lane row. */
static uint64_t lane_op(unsigned op, uint64_t a, uint64_t b, unsigned n) {
    switch (op) {
    case T_X64_PADDB: case T_X64_PADDW: case T_X64_PADDD: case T_X64_PADDQ: return a + b;
    case T_X64_PSUBB: case T_X64_PSUBW: case T_X64_PSUBD: case T_X64_PSUBQ: return a - b;
    case T_X64_PMULLW: return a * b;
    case T_X64_PMULUDQ: return (a & 0xffffffff) * (b & 0xffffffff);
    case T_X64_PMINUB: return a < b ? a : b;
    case T_X64_PCMPEQB: case T_X64_PCMPEQW: case T_X64_PCMPEQD: return a == b ? ~0ull : 0;
    case T_X64_PCMPGTB: case T_X64_PCMPGTW: case T_X64_PCMPGTD: return sext(a, n) > sext(b, n) ? ~0ull : 0;
    case T_X64_ADDPS: case T_X64_ADDPD: return farith(T_X64_FADD, a, b, n);
    case T_X64_SUBPS: case T_X64_SUBPD: return farith(T_X64_FSUB, a, b, n);
    case T_X64_MULPS: case T_X64_MULPD: return farith(T_X64_FMUL, a, b, n);
    case T_X64_DIVPS: case T_X64_DIVPD: return farith(T_X64_FDIV, a, b, n);
    case T_X64_MINPS: case T_X64_MINPD: return fminmax(false, a, b, n);
    default: return fminmax(true, a, b, n); /* maxps, maxpd */
    }
}

static bool lanewise(ctx *c, unsigned n) {
    vec a = {0, 0}, b = {0, 0}, r = {0, 0};
    if (!rdv(c, 1, &a) || !rdv(c, 2, &b)) return false;
    uint64_t need = c->in->op == T_X64_PMULUDQ ? 0xffffffff : mask(n); /* it reads the low halves */
    for (unsigned k = 0; k < 16 / n; k++) {
        if ((lane(a.d, k, n) & lane(b.d, k, n) & need) != need) continue;
        r.v |= at_lane(lane_op(c->in->op, lane(a.v, k, n), lane(b.v, k, n), n), k, n);
        r.d |= at_lane(~0ull, k, n);
    }
    return putv(c, 0, r);
}

/* The low lanes of a and b by turns, a's first. */
static bool unpack(ctx *c, unsigned n) {
    vec a = {0, 0}, b = {0, 0}, r = {0, 0};
    if (!rdv(c, 1, &a) || !rdv(c, 2, &b)) return false;
    for (unsigned k = 0; k < 16 / n; k++) {
        const vec *s = k & 1 ? &b : &a;
        r.v |= at_lane(lane(s->v, k / 2, n), k, n);
        r.d |= at_lane(lane(s->d, k / 2, n), k, n);
    }
    return putv(c, 0, r);
}

/* Runs a row of 16 bytes; *took is false when the row is none. */
static bool vector(ctx *c, bool *took) {
    vec a = {0, 0}, b = {0, 0}, r = {0, 0};
    uint64_t k = 0;
    unsigned o = c->in->op;
    *took = true;
    switch (o) {
    case T_X64_PADDB: case T_X64_PSUBB: case T_X64_PMINUB: case T_X64_PCMPEQB: case T_X64_PCMPGTB: return lanewise(c, 1);
    case T_X64_PADDW: case T_X64_PSUBW: case T_X64_PMULLW: case T_X64_PCMPEQW: case T_X64_PCMPGTW: return lanewise(c, 2);
    case T_X64_PADDD: case T_X64_PSUBD: case T_X64_PCMPEQD: case T_X64_PCMPGTD: return lanewise(c, 4);
    case T_X64_PADDQ: case T_X64_PSUBQ: case T_X64_PMULUDQ: return lanewise(c, 8);
    case T_X64_ADDPS: case T_X64_SUBPS: case T_X64_MULPS: case T_X64_DIVPS: case T_X64_MINPS: case T_X64_MAXPS: return lanewise(c, 4);
    case T_X64_ADDPD: case T_X64_SUBPD: case T_X64_MULPD: case T_X64_DIVPD: case T_X64_MINPD: case T_X64_MAXPD: return lanewise(c, 8);
    case T_X64_PUNPCKLBW: return unpack(c, 1);
    case T_X64_PUNPCKLWD: return unpack(c, 2);
    case T_X64_PUNPCKLDQ: return unpack(c, 4);
    case T_X64_PUNPCKLQDQ: return unpack(c, 8);
    case T_X64_PAND: case T_X64_PANDN: case T_X64_POR: case T_X64_PXOR:
    case T_X64_ANDP: case T_X64_ANDNP: case T_X64_ORP: case T_X64_XORP: /* a bit is defined where both operands' are */
        if (!rdv(c, 1, &a) || !rdv(c, 2, &b)) return false;
        r.v = o == T_X64_PAND || o == T_X64_ANDP ? a.v & b.v : o == T_X64_PANDN || o == T_X64_ANDNP ? ~a.v & b.v
              : o == T_X64_POR || o == T_X64_ORP ? a.v | b.v : a.v ^ b.v;
        r.d = a.d & b.d;
        return putv(c, 0, r);
    case T_X64_PSRLW: case T_X64_PSRLQ: case T_X64_PSLLQ: { /* a count of the lane's bits or more gives 0 */
        unsigned n = o == T_X64_PSRLW ? 2 : 8;
        if (!rdv(c, 1, &a) || !rd(c, 2, 1, &k)) return false;
        for (unsigned j = 0; j < 16 / n; j++) {
            uint64_t v = lane(a.v, j, n), nd = ~lane(a.d, j, n) & mask(n); /* undefined bits move too */
            v = k >= 8 * n ? 0 : o == T_X64_PSLLQ ? v << k : v >> k;
            nd = k >= 8 * n ? 0 : o == T_X64_PSLLQ ? nd << k : nd >> k;
            r.v |= at_lane(v, j, n);
            r.d |= at_lane(~nd, j, n);
        }
        return putv(c, 0, r);
    }
    case T_X64_PSRLDQ: case T_X64_PSLLDQ: { /* by bytes, over the whole register */
        if (!rdv(c, 1, &a) || !rd(c, 2, 1, &k)) return false;
        u128 nd = ~a.d;
        if (k > 15) return putv(c, 0, (vec){0, ~(u128)0});
        r.v = o == T_X64_PSRLDQ ? a.v >> (8 * k) : a.v << (8 * k);
        r.d = ~(o == T_X64_PSRLDQ ? nd >> (8 * k) : nd << (8 * k));
        return putv(c, 0, r);
    }
    case T_X64_PSHUFD:
        if (!rdv(c, 1, &a) || !rd(c, 2, 1, &k)) return false;
        for (unsigned j = 0; j < 4; j++) {
            r.v |= at_lane(lane(a.v, (k >> (2 * j)) & 3, 4), j, 4);
            r.d |= at_lane(lane(a.d, (k >> (2 * j)) & 3, 4), j, 4);
        }
        return putv(c, 0, r);
    case T_X64_PEXTRW: /* a word, zero-extended: the general register is written whole */
        if (!rdv(c, 1, &a) || !rd(c, 2, 1, &k)) return false;
        if (lane(a.d, k & 7, 2) != 0xffff) return fail(c, M_SIM_UNDEF, "reads a lane whose bits are not defined");
        return put(c, &(wr){0, 4, lane(a.v, k & 7, 2), false, false, 0, false});
    case T_X64_PINSRW: {
        uint64_t w;
        if (!rdv(c, 1, &a) || !rd(c, 2, 2, &w) || !rd(c, 3, 1, &k)) return false;
        u128 m = at_lane(~0ull, k & 7, 2);
        return putv(c, 0, (vec){(a.v & ~m) | at_lane(w, k & 7, 2), a.d | m});
    }
    case T_X64_VZERO: return putv(c, 0, (vec){0, ~(u128)0});
    case T_X64_VONES: return putv(c, 0, (vec){~(u128)0, ~(u128)0});
    case T_X64_SQRTPS: case T_X64_SQRTPD: case T_X64_CMPPS: case T_X64_CMPPD: {
        unsigned n = o == T_X64_SQRTPS || o == T_X64_CMPPS ? 4 : 8;
        bool cmp = o == T_X64_CMPPS || o == T_X64_CMPPD;
        if (!rdv(c, 1, &a) || (cmp && (!rdv(c, 2, &b) || !rd(c, 3, 1, &k)))) return false;
        for (unsigned j = 0; j < 16 / n; j++) {
            if (lane(a.d, j, n) != mask(n) || (cmp && lane(b.d, j, n) != mask(n))) continue;
            r.v |= at_lane(!cmp ? fsqrt_(lane(a.v, j, n), n) : fpred((unsigned)k, lane(a.v, j, n), lane(b.v, j, n), n) ? ~0ull : 0, j, n);
            r.d |= at_lane(~0ull, j, n);
        }
        return putv(c, 0, r);
    }
    case T_X64_FMOV:
        if (c->in->width == 16) return mov16(c);
        [[fallthrough]];
    default: *took = false; return true;
    }
}

/* ---- the rows ------------------------------------------------------------------------------ */

static uint64_t ccreads(unsigned cc) { return t_x64_target()->ccreads[cc]; }

m_simstop m_sim_inst(m_simstate *s, const m_inst *in) {
    const m_target *t = t_x64_target();
    ctx c = {s, in, m_desc(t, in->op), M_SIM_NEXT};
    s->why = nullptr;
    if (!c.d || in->ops + in->nops > s->f->opnds.len) {
        s->why = "not an x86-64 instruction";
        return M_SIM_UNSUPPORTED;
    }
    bool took;
    if (!vector(&c, &took) || took) return c.stop;
    unsigned w = in->width ? in->width : 8;
    uint64_t m = mask(w), a = 0, b = 0, r = 0, fl = 0, fin = 0;
    wr out[2];
    unsigned nout = 0;
    bool setfl = false; /* the row's flag bits come from fl */
    switch (in->op) {
    case T_X64_MOV:
        if (w == 8 && op(&c, 1)->kind != M_OK_IMM) { /* a whole copy: undefined bits travel as such */
            m_simval sv;
            if (!rd_raw(&c, 1, &sv)) break;
            out[nout++] = (wr){0, 8, sv.v, false, true, sv.d, false};
            break;
        }
        if (!rd(&c, 1, w, &a)) break;
        if (op(&c, 1)->kind == M_OK_IMM) a = (uint64_t)sext(a, w < 4 ? w : 4) & m; /* imm32, sign-extended */
        out[nout++] = (wr){0, w, a, false, false, 0, false};
        break;
    case T_X64_MOVABS:
        if (!rd(&c, 1, 8, &a)) break;
        out[nout++] = (wr){0, 8, a, false, false, 0, false};
        break;
    case T_X64_MOVZB:
    case T_X64_MOVZW:
    case T_X64_MOVSB:
    case T_X64_MOVSW:
    case T_X64_MOVSL: {
        unsigned sw = in->op == T_X64_MOVZB || in->op == T_X64_MOVSB ? 1 : in->op == T_X64_MOVSL ? 4 : 2;
        bool sx = in->op == T_X64_MOVSB || in->op == T_X64_MOVSW || in->op == T_X64_MOVSL;
        if (!rd(&c, 1, sw, &a)) break;
        out[nout++] = (wr){0, w, sx ? (uint64_t)sext(a, sw) : a, false, false, 0, false};
        break;
    }
    case T_X64_LEA:
        if (op(&c, 1)->kind != M_OK_MEM) {
            fail(&c, M_SIM_UNSUPPORTED, "lea of no memory");
            break;
        }
        if (!address(&c, op(&c, 1)->reg, &a)) break;
        out[nout++] = (wr){0, w, a, false, false, 0, false};
        break;
    case T_X64_ADD:
    case T_X64_ADC:
    case T_X64_SUB:
    case T_X64_SBB:
    case T_X64_CMP: {
        bool cmp = in->op == T_X64_CMP, carry = in->op == T_X64_ADC || in->op == T_X64_SBB;
        uint32_t ka = cmp ? 0 : 1, kb = cmp ? 1 : 2;
        if (!rd(&c, ka, w, &a) || !rd(&c, kb, w, &b)) break;
        if (op(&c, kb)->kind == M_OK_IMM) b = (uint64_t)sext(b, w < 4 ? w : 4) & m;
        uint64_t cin = 0;
        if (carry) {
            if (!flags_in(&c, T_CF, &fin)) break;
            cin = (fin & T_CF) ? 1 : 0;
        }
        bool add = in->op == T_X64_ADD || in->op == T_X64_ADC;
        r = (add ? a + b + cin : a - b - cin) & m;
        fl = add ? add_flags(a, b, cin, r, w) : sub_flags(a, b, cin, r, w);
        setfl = true;
        if (!cmp) out[nout++] = (wr){0, w, r, false, false, 0, false};
        break;
    }
    case T_X64_AND:
    case T_X64_OR:
    case T_X64_XOR:
    case T_X64_TEST: {
        bool test = in->op == T_X64_TEST;
        uint32_t ka = test ? 0 : 1, kb = test ? 1 : 2;
        if (!rd(&c, ka, w, &a) || !rd(&c, kb, w, &b)) break;
        if (op(&c, kb)->kind == M_OK_IMM) b = (uint64_t)sext(b, w < 4 ? w : 4) & m;
        r = (in->op == T_X64_OR ? a | b : in->op == T_X64_XOR ? a ^ b : a & b) & m;
        fl = zsp(r, w);
        setfl = true;
        if (!test) out[nout++] = (wr){0, w, r, false, false, 0, false};
        break;
    }
    case T_X64_NEG:
        if (!rd(&c, 1, w, &a)) break;
        r = (0 - a) & m;
        fl = sub_flags(0, a, 0, r, w);
        setfl = true;
        out[nout++] = (wr){0, w, r, false, false, 0, false};
        break;
    case T_X64_NOT:
        if (!rd(&c, 1, w, &a)) break;
        out[nout++] = (wr){0, w, ~a & m, false, false, 0, false};
        break;
    case T_X64_IMUL:
    case T_X64_IMUL3: {
        if (!rd(&c, 1, w, &a) || !rd(&c, 2, w, &b)) break;
        if (in->op == T_X64_IMUL3 || op(&c, 2)->kind == M_OK_IMM) b = (uint64_t)sext(b, w < 4 ? w : 4) & m;
        s128 p = (s128)sext(a, w) * (s128)sext(b, w);
        r = (uint64_t)p & m;
        bool ovf = (s128)sext(r, w) != p;
        fl = ovf ? T_CF | T_OF : 0;
        setfl = true;
        out[nout++] = (wr){0, w, r, false, false, 0, false};
        break;
    }
    case T_X64_MUL1:
    case T_X64_IMUL1: {
        if (!rd(&c, 2, w, &a) || !rd(&c, 3, w, &b)) break;
        uint64_t lo, hi;
        bool ovf;
        if (in->op == T_X64_MUL1) {
            u128 p = (u128)a * (u128)b;
            lo = (uint64_t)p & m;
            hi = (uint64_t)(p >> (8 * w)) & m;
            ovf = hi != 0;
        } else {
            s128 p = (s128)sext(a, w) * (s128)sext(b, w);
            lo = (uint64_t)p & m;
            hi = (uint64_t)(p >> (8 * w)) & m;
            ovf = (s128)sext(lo, w) != p;
        }
        fl = ovf ? T_CF | T_OF : 0;
        setfl = true;
        out[nout++] = (wr){0, w, lo, false, false, 0, false};
        out[nout++] = (wr){1, w, hi, false, false, 0, false};
        break;
    }
    case T_X64_DIV:
    case T_X64_IDIV: {
        uint64_t lo, hi, dv;
        if (!rd(&c, 2, w, &lo) || !rd(&c, 3, w, &hi) || !rd(&c, 4, w, &dv)) break;
        if (dv == 0) {
            fail(&c, M_SIM_DIVIDE, "division by zero");
            break;
        }
        u128 n = ((u128)hi << (8 * w)) | lo;
        if (in->op == T_X64_DIV) {
            u128 q = n / dv, rm = n % dv;
            if (q > m) {
                fail(&c, M_SIM_DIVIDE, "the quotient does not fit");
                break;
            }
            out[nout++] = (wr){0, w, (uint64_t)q, false, false, 0, false};
            out[nout++] = (wr){1, w, (uint64_t)rm, false, false, 0, false};
        } else {
            unsigned bits = 16 * w;
            s128 sn = (s128)(n << (128 - bits)) >> (128 - bits);
            s128 sd = sext(dv, w);
            s128 lim = (s128)1 << (8 * w - 1);
            if (sd == -1 && sn == (s128)((u128)1 << 127)) { /* the one quotient s128 cannot hold */
                fail(&c, M_SIM_DIVIDE, "the quotient does not fit");
                break;
            }
            s128 q = sn / sd, rm = sn % sd;
            if (q >= lim || q < -lim) {
                fail(&c, M_SIM_DIVIDE, "the quotient does not fit");
                break;
            }
            out[nout++] = (wr){0, w, (uint64_t)q & m, false, false, 0, false};
            out[nout++] = (wr){1, w, (uint64_t)rm & m, false, false, 0, false};
        }
        break;
    }
    case T_X64_CXX:
        if (!rd(&c, 1, w, &a)) break;
        out[nout++] = (wr){0, w, (a & sbit(w)) ? m : 0, false, false, 0, false};
        break;
    case T_X64_SHL:
    case T_X64_SHR:
    case T_X64_SAR:
    case T_X64_ROL:
    case T_X64_ROR: {
        if (!rd(&c, 1, w, &a) || !rd(&c, 2, 1, &b)) break;
        unsigned n = (unsigned)(b & (w == 8 ? 63 : 31)), bits = 8 * w;
        switch (in->op) {
        case T_X64_SHL: r = n >= bits ? 0 : a << n; break;
        case T_X64_SHR: r = n >= bits ? 0 : a >> n; break;
        case T_X64_SAR: r = (uint64_t)(sext(a, w) >> (n >= bits ? bits - 1 : n)); break;
        default: {
            unsigned k = n % bits;
            uint64_t left = in->op == T_X64_ROL ? k : (bits - k) % bits;
            r = left ? (a << left) | (a >> (bits - left)) : a;
            break;
        }
        }
        out[nout++] = (wr){0, w, r & m, false, false, 0, false};
        break;
    }
    case T_X64_SHLD:
    case T_X64_SHRD: { /* 64 bits only; a count of 0 leaves dst (the flags are clobbered anyway) */
        uint64_t sv;
        if (!rd(&c, 1, 8, &a) || !rd(&c, 2, 8, &sv) || !rd(&c, 3, 1, &b)) break;
        unsigned n = (unsigned)(b & 63);
        if (n == 0) r = a;
        else if (in->op == T_X64_SHLD) r = (a << n) | (sv >> (64 - n));
        else r = (a >> n) | (sv << (64 - n));
        out[nout++] = (wr){0, 8, r, false, false, 0, false};
        break;
    }
    case T_X64_BSF:
    case T_X64_BSR:
        if (!rd(&c, 1, w, &a)) break;
        fl = a == 0 ? T_ZF : 0;
        setfl = true;
        if (a == 0) out[nout++] = (wr){0, w, 0, true, false, 0, false};
        else out[nout++] = (wr){0, w, in->op == T_X64_BSF ? (uint64_t)__builtin_ctzll(a) : (uint64_t)(63 - __builtin_clzll(a)), false, false, 0, false};
        break;
    case T_X64_BSWAP:
        if (!rd(&c, 1, w, &a)) break;
        out[nout++] = (wr){0, w, w == 8 ? __builtin_bswap64(a) : __builtin_bswap32((uint32_t)a), false, false, 0, false};
        break;
    case T_X64_SETCC:
        if (in->cc >= T_NCC || !flags_in(&c, ccreads(in->cc), &fin)) break;
        out[nout++] = (wr){0, 1, m_sim_cc(in->cc, fin) ? 1 : 0, false, false, 0, false};
        break;
    case T_X64_CMOVCC:
        /* the source is read either way (a memory source is loaded even when the condition
         * fails), and a 32-bit cmov clears the upper half either way */
        if (in->cc >= T_NCC || !rd(&c, 1, w, &a) || !rd(&c, 2, w, &b) || !flags_in(&c, ccreads(in->cc), &fin)) break;
        out[nout++] = (wr){0, w, m_sim_cc(in->cc, fin) ? b : a, false, false, 0, false};
        break;
    case T_X64_XCHG:
        if (w == 8) {
            m_simval sa, sb;
            if (!rd_raw(&c, 2, &sa) || !rd_raw(&c, 3, &sb)) break;
            out[nout++] = (wr){0, 8, sb.v, false, true, sb.d, false};
            out[nout++] = (wr){1, 8, sa.v, false, true, sa.d, false};
            break;
        }
        if (!rd(&c, 2, w, &a) || !rd(&c, 3, w, &b)) break;
        out[nout++] = (wr){0, w, b, false, false, 0, false};
        out[nout++] = (wr){1, w, a, false, false, 0, false};
        break;
    case T_X64_XCHGM: /* register and memory swap */
        if (!rd(&c, 1, w, &a) || !rd(&c, 2, w, &b)) break;
        out[nout++] = (wr){2, w, a, false, false, 0, false}; /* memory first: its address may use the register */
        out[nout++] = (wr){0, w, b, false, false, 0, false};
        break;
    case T_X64_XADD: /* the register gets the old memory, the memory the sum */
        if (!rd(&c, 1, w, &a) || !rd(&c, 2, w, &b)) break;
        r = (a + b) & m;
        fl = add_flags(b, a, 0, r, w);
        setfl = true;
        out[nout++] = (wr){2, w, r, false, false, 0, false};
        out[nout++] = (wr){0, w, b, false, false, 0, false};
        break;
    case T_X64_CMPXCHG: { /* new, rax, memory: flags of cmp rax, memory */
        uint64_t nv, mv;
        m_simval acc;
        if (!rd(&c, 1, w, &nv) || !rd(&c, 2, w, &a) || !rd(&c, 3, w, &mv) || !rd_raw(&c, 2, &acc)) break;
        fl = sub_flags(a, mv, 0, (a - mv) & m, w);
        setfl = true;
        if (a == mv) { /* rax stays as it was, all of it */
            out[nout++] = (wr){3, w, nv, false, false, 0, false};
            out[nout++] = (wr){0, 8, acc.v, false, true, acc.d, false};
        } else {
            out[nout++] = (wr){3, w, mv, false, false, 0, false};
            out[nout++] = (wr){0, w, mv, false, false, 0, false};
        }
        break;
    }
    case T_X64_MFENCE: break; /* one thread: nothing to order */
    case T_X64_PUSH: { /* carries undefined bits like an 8-byte mov */
        uint64_t sp;
        m_simval pv = {0, ~0ull, 0, 0};
        if (op(&c, 0)->kind == M_OK_IMM) {
            if (!rd(&c, 0, 8, &a)) break;
            pv.v = (uint64_t)sext(a, 4);
        } else if (!rd_raw(&c, 0, &pv)) {
            break;
        }
        if (!reg64(&c, T_RSP, true, &sp)) break;
        sp -= 8;
        bool stored;
        if (s->store_d) stored = s->store_d(s->ctx, sp, 8, pv.v, pv.d);
        else if (pv.d != ~0ull) {
            fail(&c, M_SIM_UNDEF, "a push of bits that are not defined");
            break;
        } else stored = s->store && s->store(s->ctx, sp, 8, pv.v);
        if (!stored) {
            fail(&c, M_SIM_MEMORY, "a push was refused");
            break;
        }
        s->p[T_RSP].v = sp;
        break;
    }
    case T_X64_POP: {
        uint64_t sp, pd = ~0ull;
        if (!reg64(&c, T_RSP, true, &sp)) break;
        if (s->load_d ? !s->load_d(s->ctx, sp, 8, &a, &pd) : (!s->load || !s->load(s->ctx, sp, 8, &a))) {
            fail(&c, M_SIM_MEMORY, "a pop was refused");
            break;
        }
        s->p[T_RSP].v = sp + 8;
        out[nout++] = (wr){0, 8, a, false, true, pd, false};
        break;
    }
    case T_X64_FMOV:
        if (op(&c, 1)->kind == M_OK_MEM && op(&c, 0)->kind == M_OK_REG) { /* a load clears the rest */
            if (w == 8) {
                m_simval sv;
                if (!rd_raw(&c, 1, &sv)) break;
                out[nout++] = (wr){0, 8, sv.v, false, true, sv.d, false};
            } else if (rd(&c, 1, 4, &a)) {
                out[nout++] = (wr){0, 8, a, false, false, 0, false};
            }
            break;
        }
        if (w == 8) { /* whole: undefined bits travel as such, as with mov */
            m_simval sv;
            if (!rd_raw(&c, 1, &sv)) break;
            out[nout++] = (wr){0, 8, sv.v, false, true, sv.d, false};
            break;
        }
        if (!rd(&c, 1, 4, &a)) break;
        out[nout++] = (wr){0, 4, a, false, false, 0, true};
        break;
    case T_X64_MOVGX: { /* movd / movq into xmm: a copy, undefined bits travelling as such; the rest is cleared */
        vec g;
        if (!rdv(&c, 1, &g)) break;
        u128 hi = ~(u128)mask(w);
        (void)putv(&c, 0, (vec){g.v & ~hi, g.d | hi});
        break;
    }
    case T_X64_MOVXG: /* out of xmm: a 32-bit write clears the upper half */
        if (!rd(&c, 1, w, &a)) break;
        out[nout++] = (wr){0, w, a, false, false, 0, false};
        break;
    case T_X64_FADD:
    case T_X64_FSUB:
    case T_X64_FMUL:
    case T_X64_FDIV:
    case T_X64_FMIN:
    case T_X64_FMAX:
        if (!rd(&c, 1, w, &a) || !rd(&c, 2, w, &b)) break;
        r = in->op == T_X64_FMIN || in->op == T_X64_FMAX ? fminmax(in->op == T_X64_FMAX, a, b, w) : farith(in->op, a, b, w);
        out[nout++] = (wr){0, w, r, false, false, 0, true};
        break;
    case T_X64_FSQRT:
        if (!rd(&c, 1, w, &a)) break;
        out[nout++] = (wr){0, w, fsqrt_(a, w), false, false, 0, true};
        break;
    case T_X64_UCOMIS: { /* unordered: ZF PF CF; below: CF; equal: ZF; OF SF AF cleared */
        if (!rd(&c, 0, w, &a) || !rd(&c, 1, w, &b)) break;
        if (fnan(a, w) || fnan(b, w)) fl = T_ZF | T_PF | T_CF;
        else fl = fval(a, w) < fval(b, w) ? T_CF : fval(a, w) == fval(b, w) ? T_ZF : 0;
        setfl = true;
        break;
    }
    case T_X64_CMPS:
        if (!rd(&c, 1, w, &a) || !rd(&c, 2, w, &b) || !rd(&c, 3, 1, &r)) break;
        out[nout++] = (wr){0, w, fpred((unsigned)r, a, b, w) ? mask(w) : 0, false, false, 0, true};
        break;
    case T_X64_CVTTSS2SI:
    case T_X64_CVTTSD2SI: {
        unsigned fw = in->op == T_X64_CVTTSS2SI ? 4 : 8;
        if (!rd(&c, 1, fw, &a)) break;
        out[nout++] = (wr){0, w, ftrunc_int(a, fw, w), false, false, 0, false};
        break;
    }
    case T_X64_CVTSI2SS:
    case T_X64_CVTSI2SD: {
        unsigned fw = in->op == T_X64_CVTSI2SS ? 4 : 8;
        if (!rd(&c, 1, w, &a)) break;
        int64_t x = sext(a, w);
        out[nout++] = (wr){0, fw, fw == 4 ? of_f((float)x) : of_d((double)x), false, false, 0, true};
        break;
    }
    case T_X64_CVTSS2SD:
        if (!rd(&c, 1, 4, &a)) break;
        out[nout++] = (wr){0, 8, fwiden(a), false, false, 0, true};
        break;
    case T_X64_CVTSD2SS:
        if (!rd(&c, 1, 8, &a)) break;
        out[nout++] = (wr){0, 4, fnarrow(a), false, false, 0, true};
        break;
    case T_X64_JCC:
        if (in->cc >= T_NCC || !flags_in(&c, ccreads(in->cc), &fin)) break;
        if (m_sim_cc(in->cc, fin)) {
            s->block = op(&c, 0)->reg;
            return M_SIM_BRANCH;
        }
        return M_SIM_NEXT;
    case T_X64_JMP: s->block = op(&c, 0)->reg; return M_SIM_BRANCH;
    case T_X64_CALL:
    case T_X64_CALL_PN: s->target = op(&c, 0)->reg; return M_SIM_CALL;
    case T_X64_CALLR:
        if (!rd(&c, 0, 8, &s->addr)) break;
        s->target = M_NONE;
        return M_SIM_CALL;
    case T_X64_RET: return M_SIM_RET;
    case T_X64_TAILJMP: s->target = op(&c, 0)->reg; return M_SIM_TAIL;
    case T_X64_UD2: s->why = "ud2"; return M_SIM_INVALID_OP;
    default: fail(&c, M_SIM_UNSUPPORTED, "a row the simulator does not run"); break;
    }
    if (c.stop != M_SIM_NEXT) return c.stop;
    for (unsigned i = 0; i < nout; i++)
        if (!put(&c, &out[i])) return c.stop;
    switch ((m_flagfx)c.d->flagfx) {
    case M_FL_WRITES:
    case M_FL_READS_WRITES:
        s->flags = setfl ? fl & c.d->fdefs : 0;
        s->fdef = c.d->fdefs;
        break;
    case M_FL_CLOBBERS: s->fdef = 0; break;
    default: break;
    }
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *x = op(&c, k);
        if (x->kind == M_OK_FLAGS && x->role == M_DEF && x->reg < s->f->vregs.len) s->v[x->reg] = (m_simval){s->flags, s->fdef, 0, 0};
    }
    return M_SIM_NEXT;
}

/* ---- a whole function ---------------------------------------------------------------------- */

static m_simval *reg_of(m_simstate *s, const m_opnd *x) {
    if (x->phys) return x->reg < T_NPREGS ? &s->p[x->reg] : nullptr;
    return x->reg < s->f->vregs.len ? &s->v[x->reg] : nullptr;
}

/* The fixed register of an operand past a call's or a return's row. */
static int fixed_of(const m_opnd *x) {
    if (x->phys) return x->reg < T_NPREGS ? (int)x->reg : -1;
    return x->cons == M_C_FIXED && x->fixed < T_NPREGS ? x->fixed : -1;
}

static m_simstop stop_at(m_simstate *s, m_simstop st, uint32_t b, uint32_t i, const char *why) {
    s->at_block = b;
    s->at_inst = i;
    if (why) s->why = why;
    return st;
}

m_simstop m_sim_run(m_simstate *s, uint64_t limit) {
    const m_func *f = s->f;
    const m_target *t = t_x64_target();
    uint32_t b = f->entry;
    s->steps = 0;
    for (;;) {
        if (b >= f->blocks.len) return stop_at(s, M_SIM_UNSUPPORTED, b, M_NONE, "a branch to no block");
        const m_block *bk = m_func_block(f, b);
        uint32_t next = M_NONE;
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            if (++s->steps > limit) return stop_at(s, M_SIM_LIMIT, b, i, "the step limit");
            const m_instdesc *d = m_desc(t, in->op);
            if (in->op == M_OP_ARGS) { /* the arguments, from their registers */
                for (uint32_t k = 0; k < in->nops; k++) {
                    const m_opnd *x = m_func_opnd(f, in->ops + k);
                    int r = fixed_of(x);
                    m_simval *p = reg_of(s, x);
                    if (r < 0 || !p) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "an argument without its register");
                    *p = s->p[r];
                }
                continue;
            }
            if (in->op == M_OP_CFI) continue; /* a note for the unwinder */
            if (!d) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "an op the simulator does not run");
            /* operands past the row: a call's arguments and results, a return's results */
            if (d->flags & (M_IF_CALL | M_IF_RET)) {
                for (uint32_t k = d->nops; k < in->nops; k++) {
                    const m_opnd *x = m_func_opnd(f, in->ops + k);
                    if (x->kind != M_OK_REG || x->role != M_USE) continue;
                    int r = fixed_of(x);
                    m_simval *p = reg_of(s, x);
                    if (r < 0 || !p) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "a value passed in no register");
                    s->p[r] = *p;
                }
            }
            m_simstop st = m_sim_inst(s, in);
            switch (st) {
            case M_SIM_NEXT: continue;
            case M_SIM_BRANCH: {
                /* the passed values of the jump (a conditional branch passes none) */
                const m_opnd *bo = nullptr;
                for (uint32_t k = 0; k < in->nops; k++)
                    if (m_func_opnd(f, in->ops + k)->kind == M_OK_BLOCK) bo = m_func_opnd(f, in->ops + k);
                if (!bo || s->block >= f->blocks.len) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "a branch to no block");
                const m_block *tb = m_func_block(f, s->block);
                if (bo->nargs != tb->nparams) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "passed values do not fit");
                m_simval tmp[64];
                if (bo->nargs > 64) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "too many passed values");
                for (uint32_t k = 0; k < bo->nargs; k++) {
                    uint32_t vr = *(const uint32_t *)g_vec_at(&f->pool, bo->args + k);
                    if (vr >= f->vregs.len) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "a passed value out of range");
                    tmp[k] = s->v[vr];
                }
                for (uint32_t k = 0; k < bo->nargs; k++) {
                    uint32_t pr = *(const uint32_t *)g_vec_at(&f->pool, tb->params + k);
                    if (pr >= f->vregs.len) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "a parameter out of range");
                    s->v[pr] = tmp[k];
                }
                next = s->block;
                break;
            }
            case M_SIM_CALL: {
                if (!s->call) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "a call with no handler");
                m_simval regs[T_NPREGS];
                memcpy(regs, s->p, sizeof regs);
                for (unsigned r = 0; r < T_NPREGS; r++)
                    if (d->clobbers & (1ull << r)) s->p[r].d = s->p[r].dh = 0;
                s->fdef = 0;
                m_simstop cs = s->call(s->ctx, s, regs, s->target, s->addr);
                if (cs != M_SIM_NEXT) return stop_at(s, cs, b, i, nullptr);
                for (uint32_t k = d->nops; k < in->nops; k++) { /* the results */
                    const m_opnd *x = m_func_opnd(f, in->ops + k);
                    if (x->kind != M_OK_REG || x->role != M_DEF) continue;
                    int r = fixed_of(x);
                    m_simval *p = reg_of(s, x);
                    if (r < 0 || !p) return stop_at(s, M_SIM_UNSUPPORTED, b, i, "a result in no register");
                    *p = s->p[r];
                }
                continue;
            }
            default: return stop_at(s, st, b, i, nullptr);
            }
            break;
        }
        if (next == M_NONE) return stop_at(s, M_SIM_UNSUPPORTED, b, M_NONE, "the block falls off its end");
        b = next;
    }
}
